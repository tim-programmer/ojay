// Syntax trees as Jai source text (editor tools: what a macro call or an
// #insert of Code expands to). Rewrites the checker made are printed as what
// they stand for: implicit conversions as their operand, an #insert as the
// statements it inserted, a nested macro call as its expansion.
#include <cstdio>

#include "ast.h"

namespace ojay {
namespace {

class Printer {
 public:
  std::string out;

  void expr(const Expr* e, int parent_prec = 0) {
    if (!e) return;
    switch (e->kind) {
      case NK::IntLit: {
        unsigned __int128 v = static_cast<const IntLit*>(e)->value;
        std::string s;
        do {
          s.insert(s.begin(), char('0' + (int)(v % 10)));
          v /= 10;
        } while (v);
        out += s;
        return;
      }
      case NK::FloatLit: {
        char buf[64];
        snprintf(buf, sizeof buf, "%.17g", static_cast<const FloatLit*>(e)->value);
        std::string s = buf;
        if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
        out += s;
        return;
      }
      case NK::StringLit: string(static_cast<const StringLit*>(e)->value); return;
      case NK::BoolLit: out += static_cast<const BoolLit*>(e)->value ? "true" : "false"; return;
      case NK::NullLit: out += "null"; return;
      case NK::Ident: {
        auto* id = static_cast<const Ident*>(e);
        if (id->backtick) out += "`";
        if (id->poly) out += "$";
        out += id->name;
        if (id->constraint) {
          out += id->constraint_interface ? "/interface " : "/";
          expr(id->constraint, 100);
        }
        return;
      }
      case NK::Unary: {
        auto* u = static_cast<const Unary*>(e);
        static const char* ops[] = {"-", "+", "!", "~", "*", "<< "};
        out += ops[(int)u->op];
        expr(u->operand, 100);
        return;
      }
      case NK::Binary: {
        auto* b = static_cast<const Binary*>(e);
        int p = prec(b->op);
        if (p < parent_prec) out += "(";
        expr(b->lhs, p);
        out += " ";
        out += binop_str(b->op);
        out += " ";
        expr(b->rhs, p + 1);
        if (p < parent_prec) out += ")";
        return;
      }
      case NK::Call: {
        auto* c = static_cast<const Call*>(e);
        if (c->force_inline) out += "inline ";
        expr(c->callee, 100);
        out += "(";
        args(c->args);
        out += ")";
        return;
      }
      case NK::Index: {
        auto* i = static_cast<const Index*>(e);
        expr(i->base, 100);
        out += "[";
        expr(i->index);
        out += "]";
        return;
      }
      case NK::Member: {
        auto* m = static_cast<const Member*>(e);
        if (m->base) expr(m->base, 100);
        out += ".";
        out += m->name;
        return;
      }
      case NK::Cast: {
        auto* c = static_cast<const Cast*>(e);
        out += "cast";
        if (c->truncate) out += ",trunc";
        if (c->no_check) out += ",no_check";
        out += "(";
        expr(c->type_expr);
        out += ") ";
        expr(c->operand, 100);
        return;
      }
      case NK::AutoCast:
        out += "xx ";
        expr(static_cast<const AutoCast*>(e)->operand, 100);
        return;
      case NK::StructLit: {
        auto* s = static_cast<const StructLit*>(e);
        if (s->type_expr) expr(s->type_expr, 100);
        out += ".{";
        args(s->args);
        out += "}";
        return;
      }
      case NK::ArrayLit: {
        auto* a = static_cast<const ArrayLit*>(e);
        if (a->elem_type_expr) expr(a->elem_type_expr, 100);
        out += ".[";
        for (size_t i = 0; i < a->elems.size(); ++i) {
          if (i) out += ", ";
          expr(a->elems[i]);
        }
        out += "]";
        return;
      }
      case NK::ProcLit: proc(static_cast<const ProcLit*>(e)); return;
      case NK::StructDef: {
        auto* s = static_cast<const StructDef*>(e);
        out += s->is_union ? "union" : "struct";
        if (!s->params.empty()) {
          out += " (";
          for (size_t i = 0; i < s->params.size(); ++i) {
            if (i) out += ", ";
            decl_text(s->params[i]);
          }
          out += ")";
        }
        if (s->no_padding) out += " #no_padding";
        out += " {";
        ++depth_;
        for (const Decl* d : s->members) {
          newline();
          stmt_inline(d);
        }
        --depth_;
        newline();
        out += "}";
        return;
      }
      case NK::EnumDef: {
        auto* en = static_cast<const EnumDef*>(e);
        out += en->is_flags ? "enum_flags" : "enum";
        if (en->base_type) {
          out += " ";
          expr(en->base_type);
        }
        out += " {";
        ++depth_;
        for (auto& m : en->members) {
          newline();
          out += m.name;
          if (m.value) {
            out += " :: ";
            expr(m.value);
          }
          out += ";";
        }
        --depth_;
        newline();
        out += "}";
        return;
      }
      case NK::PtrType:
        out += "*";
        expr(static_cast<const PtrType*>(e)->elem, 100);
        return;
      case NK::ArrType: {
        auto* a = static_cast<const ArrType*>(e);
        out += "[";
        if (a->akind == ArrayKind::Dynamic) out += "..";
        else if (a->akind == ArrayKind::Fixed) expr(a->count);
        out += "]";
        expr(a->elem, 100);
        return;
      }
      case NK::ProcType: {
        auto* p = static_cast<const ProcTypeExpr*>(e);
        out += "(";
        for (size_t i = 0; i < p->params.size(); ++i) {
          if (i) out += ", ";
          if ((int)i == p->vararg && p->params[i]->kind == NK::ArrType) {
            out += "..";
            expr(static_cast<const ArrType*>(p->params[i])->elem);
          } else {
            expr(p->params[i]);
          }
        }
        out += ")";
        if (!p->returns.empty()) {
          out += " -> ";
          for (size_t i = 0; i < p->returns.size(); ++i) {
            if (i) out += ", ";
            expr(p->returns[i]);
          }
        }
        if (p->c_call) out += " #c_call";
        return;
      }
      case NK::Ifx: {
        auto* x = static_cast<const Ifx*>(e);
        if (parent_prec > 0) out += "(";
        out += "ifx ";
        expr(x->cond);
        if (x->then_e) {
          out += " then ";
          expr(x->then_e);
        }
        out += " else ";
        expr(x->else_e);
        if (parent_prec > 0) out += ")";
        return;
      }
      case NK::ImplicitConv: expr(static_cast<const ImplicitConv*>(e)->operand, parent_prec); return;
      case NK::TupleGet: expr(static_cast<const TupleGet*>(e)->operand, parent_prec); return;
      case NK::Library: {
        auto* l = static_cast<const LibraryExpr*>(e);
        out += l->system ? "#system_library " : "#library ";
        string(l->lib_name);
        return;
      }
      case NK::Directive: directive(static_cast<const DirectiveExpr*>(e)); return;
      case NK::CodeLit: {
        auto* c = static_cast<const CodeLit*>(e);
        out += "#code ";
        if (c->code_block) block(c->code_block);
        else expr(c->code_expr);
        return;
      }
      case NK::Expansion: {  // a macro's call, as it expanded
        auto* x = static_cast<const MacroExpansion*>(e);
        out += "/* " + (x->macro && !x->macro->name.empty() ? x->macro->name : std::string("macro")) + " expanded: */ ";
        block(x->body);
        return;
      }
      default:
        out += "/* ? */";
    }
  }

  void stmt(const Stmt* s) {
    if (!s) return;
    newline();
    stmt_inline(s);
  }

  void stmts(const std::vector<Stmt*>& v) {
    for (const Stmt* s : v) stmt(s);
  }

  void block(const Block* b) {
    out += "{";
    if (b) {
      ++depth_;
      stmts(b->stmts);
      --depth_;
      if (!b->stmts.empty()) newline();
    }
    out += "}";
  }

  // The statements, without braces, from the start of a line.
  void top(const std::vector<Stmt*>& v) {
    for (size_t i = 0; i < v.size(); ++i) {
      if (i) newline();
      stmt_inline(v[i]);
    }
  }

 private:
  int depth_ = 0;

  void newline() {
    out += "\n";
    out.append((size_t)depth_ * 4, ' ');
  }

  static int prec(BinOp op) {
    switch (op) {
      case BinOp::LogOr: return 1;
      case BinOp::LogAnd: return 2;
      case BinOp::Eq: case BinOp::Ne: case BinOp::Lt: case BinOp::Le: case BinOp::Gt: case BinOp::Ge: return 3;
      case BinOp::BitOr: return 4;
      case BinOp::BitXor: return 5;
      case BinOp::BitAnd: return 6;
      case BinOp::Shl: case BinOp::Shr: case BinOp::Rotl: case BinOp::Rotr: return 7;
      case BinOp::Add: case BinOp::Sub: return 8;
      case BinOp::Mul: case BinOp::Div: case BinOp::Mod: return 9;
    }
    return 0;
  }

  void string(const std::string& v) {
    out += "\"";
    for (unsigned char c : v) {
      switch (c) {
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        case '\r': out += "\\r"; break;
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case 0: out += "\\0"; break;
        default:
          if (c < 0x20) {
            char buf[8];
            snprintf(buf, sizeof buf, "\\x%02x", c);
            out += buf;
          } else {
            out += (char)c;
          }
      }
    }
    out += "\"";
  }

  void args(const std::vector<Arg>& v) {
    for (size_t i = 0; i < v.size(); ++i) {
      if (i) out += ", ";
      if (!v[i].name.empty()) out += v[i].name + " = ";
      if (v[i].spread) out += "..";
      expr(v[i].value);
    }
  }

  void directive(const DirectiveExpr* d) {
    const std::string& n = d->name;
    if (n == "module_argument") return expr(d->operand);
    if (n == "distinct" || n == "isa") {
      out += "#type," + n + " ";
      return expr(d->operand);
    }
    if (n == "import") {
      out += "#import ";
      if (d->operand) expr(d->operand);
      return;
    }
    if (n == "procedure_name") {
      out += "#procedure_name()";
      return;
    }
    if (n == "exists" || n == "location" || n == "procedure_of_call") {
      out += "#" + n + "(";
      expr(d->operand);
      out += ")";
      return;
    }
    out += "#" + n;
    if (n == "run") {
      if (d->stallable) out += ",stallable";
      if (d->host) out += ",host";
    }
    if (n == "insert" && d->insert_scope) {
      out += ",scope(";
      expr(d->scope_target);
      out += ")";
    }
    if (d->operand) {
      out += " ";
      expr(d->operand);
    }
    if (d->message) {
      out += ", ";
      expr(d->message);
    }
  }

  void proc(const ProcLit* p) {
    out += "(";
    for (size_t i = 0; i < p->params.size(); ++i) {
      if (i) out += ", ";
      decl_text(p->params[i]);
    }
    out += ")";
    if (!p->returns.empty()) {
      out += " -> ";
      bool paren = p->returns.size() > 1 || !p->returns[0].name.empty();
      if (paren) out += "(";
      for (size_t i = 0; i < p->returns.size(); ++i) {
        if (i) out += ", ";
        if (!p->returns[i].name.empty()) out += p->returns[i].name + ": ";
        expr(p->returns[i].type_expr);
      }
      if (paren) out += ")";
    }
    if (p->is_macro) out += " #expand";
    if (p->c_call) out += " #c_call";
    if (p->no_context) out += " #no_context";
    if (p->is_compiler) out += " #compiler";
    if (p->symmetric) out += " #symmetric";
    if (p->is_foreign) {
      out += " #foreign";
      if (p->foreign_lib) {
        out += " ";
        expr(p->foreign_lib);
      }
      if (!p->foreign_name.empty()) {
        out += " ";
        string(p->foreign_name);
      }
    }
    if (p->short_expr && (!p->body || p->lambda)) {
      out += " => ";
      expr(p->short_expr);
      return;
    }
    if (p->body) {
      out += " ";
      block(p->body);
    } else if (!p->is_foreign) {
      out += ";";
    }
  }

  // A declaration without its ';' (parameters, struct parameters).
  void decl_text(const Decl* d) {
    if (d->backtick) out += "`";
    if (d->add_context) out += "#add_context ";
    if (d->is_as) out += "#as ";
    if (d->is_using) out += "using ";
    for (size_t i = 0; i < d->names.size(); ++i) {
      if (i) out += ", ";
      if (d->is_baked) out += "$";
      if (d->auto_bake) out += "$$";
      out += d->names[i].name;
    }
    if (d->is_const) {
      if (d->type_expr) {
        out += " : ";
        expr(d->type_expr);
        out += " : ";
      } else {
        out += " :: ";
      }
    } else if (d->type_expr) {
      out += ": ";
      if (d->is_vararg) out += "..";
      expr(d->type_expr);
      if (!d->values.empty() || d->uninit) out += " = ";
    } else if (!d->values.empty()) {
      out += " := ";
    }
    if (d->uninit) out += "---";
    for (size_t i = 0; i < d->values.size(); ++i) {
      if (i) out += ", ";
      expr(d->values[i]);
    }
  }

  static bool ends_in_block(const Decl* d) {
    if (d->values.size() != 1) return false;
    NK k = d->values[0]->kind;
    if (k == NK::StructDef || k == NK::EnumDef) return true;
    if (k == NK::ProcLit) {
      auto* p = static_cast<const ProcLit*>(d->values[0]);
      return p->body && !(p->short_expr && p->lambda);
    }
    return false;
  }

  void body(const Stmt* s) {  // a loop's or an if's: always braced
    if (s && s->kind == NK::Block) return block(static_cast<const Block*>(s));
    out += "{";
    ++depth_;
    stmt(s);
    --depth_;
    newline();
    out += "}";
  }

  static const char* assign_op(Tok t) {
    switch (t) {
      case Tok::Eq: return "=";
      case Tok::PlusEq: return "+=";
      case Tok::MinusEq: return "-=";
      case Tok::StarEq: return "*=";
      case Tok::SlashEq: return "/=";
      case Tok::PercentEq: return "%=";
      case Tok::AmpEq: return "&=";
      case Tok::PipeEq: return "|=";
      case Tok::CaretEq: return "^=";
      case Tok::ShlEq: return "<<=";
      case Tok::ShrEq: return ">>=";
      case Tok::RotlEq: return "<<<=";
      case Tok::RotrEq: return ">>>=";
      default: return "=";
    }
  }

 public:
  void stmt_inline(const Stmt* s) {
    switch (s->kind) {
      case NK::Block: block(static_cast<const Block*>(s)); return;
      case NK::ExprStmt: {
        const Expr* e = static_cast<const ExprStmt*>(s)->expr;
        expr(e);
        if (e && e->kind != NK::Expansion) out += ";";
        return;
      }
      case NK::Decl: {
        auto* d = static_cast<const Decl*>(s);
        if (d->insert) {
          out += "#insert ";
          expr(d->insert);
          out += ";";
          return;
        }
        if (!d->place_name.empty()) {
          out += "#place " + d->place_name + ";";
          return;
        }
        decl_text(d);
        if (d->align) {
          out += " #align ";
          expr(d->align);
        }
        if (!ends_in_block(d)) out += ";";
        return;
      }
      case NK::Assign: {
        auto* a = static_cast<const Assign*>(s);
        for (size_t i = 0; i < a->lhs.size(); ++i) {
          if (i) out += ", ";
          expr(a->lhs[i]);
        }
        out += " ";
        out += assign_op(a->op);
        out += " ";
        for (size_t i = 0; i < a->rhs.size(); ++i) {
          if (i) out += ", ";
          expr(a->rhs[i]);
        }
        out += ";";
        return;
      }
      case NK::If: {
        auto* i = static_cast<const If*>(s);
        out += "if ";
        expr(i->cond);
        out += " ";
        body(i->then_s);
        if (i->else_s) {
          out += " else ";
          if (i->else_s->kind == NK::If) stmt_inline(i->else_s);
          else body(i->else_s);
        }
        return;
      }
      case NK::Switch: {
        auto* sw = static_cast<const Switch*>(s);
        out += "if ";
        expr(sw->subject);
        out += " == {";
        for (auto& c : sw->cases) {
          newline();
          out += "case";
          for (size_t i = 0; i < c.values.size(); ++i) {
            out += i ? ", " : " ";
            expr(c.values[i]);
          }
          out += ";";
          ++depth_;
          stmts(c.body);
          if (c.fallthrough) {
            newline();
            out += "#through;";
          }
          --depth_;
        }
        newline();
        out += "}";
        if (sw->complete) out += " #complete";
        return;
      }
      case NK::While: {
        auto* w = static_cast<const While*>(s);
        out += "while ";
        expr(w->cond);
        out += " ";
        body(w->body);
        return;
      }
      case NK::For: {
        auto* f = static_cast<const For*>(s);
        out += "for ";
        if (f->reverse) out += "< ";
        if (f->by_pointer) out += "* ";
        if (f->named) {
          out += f->it_name;
          if (f->index_name != "it_index") out += ", " + f->index_name;
          out += ": ";
        }
        if (f->iterable) {
          expr(f->iterable);
        } else {
          expr(f->range_lo);
          out += "..";
          expr(f->range_hi);
        }
        out += " ";
        body(f->body);
        return;
      }
      case NK::Return: {
        auto* r = static_cast<const Return*>(s);
        if (r->backtick) out += "`";
        out += "return";
        for (size_t i = 0; i < r->values.size(); ++i) {
          out += i ? ", " : " ";
          expr(r->values[i]);
        }
        out += ";";
        return;
      }
      case NK::Break:
      case NK::Continue: {
        auto* b = static_cast<const BreakContinue*>(s);
        if (b->backtick) out += "`";
        out += s->kind == NK::Break ? "break" : "continue";
        if (!b->label.empty()) out += " " + b->label;
        out += ";";
        return;
      }
      case NK::Defer: {
        auto* d = static_cast<const Defer*>(s);
        if (d->backtick) out += "`";
        out += "defer ";
        if (d->body && d->body->kind == NK::Block) block(static_cast<const Block*>(d->body));
        else if (d->body) stmt_inline(d->body);
        return;
      }
      case NK::Insert: {
        auto* ins = static_cast<const Insert*>(s);
        if (ins->result) {  // what it inserted, in place
          out += "// #insert ";
          Printer op;
          op.expr(ins->operand);
          out += op.out.substr(0, op.out.find('\n'));
          out += ":";
          for (const Stmt* x : ins->result->stmts) stmt(x);
          return;
        }
        out += "#insert ";
        expr(ins->operand);
        out += ";";
        return;
      }
      case NK::Remove: out += "remove " + static_cast<const Remove*>(s)->name + ";"; return;
      case NK::Import:
        out += "#import ";
        string(static_cast<const Import*>(s)->module);
        out += ";";
        return;
      case NK::Load:
        out += "#load ";
        string(static_cast<const Load*>(s)->path);
        out += ";";
        return;
      case NK::StaticIf: {
        auto* si = static_cast<const StaticIf*>(s);
        if (si->taken >= 0 && !si->in_template) {  // checked: the branch taken, in place (#if opens no scope)
          out += "// #if ";
          Printer cond;
          cond.expr(si->cond);
          out += cond.out + (si->taken ? "  (true)" : "  (false)");
          stmts(si->taken ? si->then_s : si->else_s);
          return;
        }
        out += "#if ";
        expr(si->cond);
        out += " {";
        ++depth_;
        stmts(si->then_s);
        --depth_;
        newline();
        out += "}";
        if (!si->else_s.empty()) {
          out += " else {";
          ++depth_;
          stmts(si->else_s);
          --depth_;
          newline();
          out += "}";
        }
        return;
      }
      case NK::Using:
        out += "using ";
        expr(static_cast<const UsingStmt*>(s)->target);
        out += ";";
        return;
      case NK::PushContext: {
        auto* pc = static_cast<const PushContext*>(s);
        out += "push_context ";
        expr(pc->ctx);
        out += " ";
        block(pc->body);
        return;
      }
      case NK::Asm:
        out += "#asm {" + static_cast<const AsmStmt*>(s)->text + "}";
        return;
      case NK::ModuleParams: {
        auto* m = static_cast<const ModuleParams*>(s);
        out += "#module_parameters (";
        for (size_t i = 0; i < m->module.size(); ++i) {
          if (i) out += ", ";
          decl_text(m->module[i]);
        }
        out += ")";
        if (!m->program.empty()) {
          out += " (";
          for (size_t i = 0; i < m->program.size(); ++i) {
            if (i) out += ", ";
            decl_text(m->program[i]);
          }
          out += ")";
        }
        out += ";";
        return;
      }
      default:
        out += "/* ? */";
    }
  }
};

}  // namespace

std::string print_expr(const Expr* e) {
  Printer p;
  p.expr(e);
  return p.out;
}

std::string print_stmts(const std::vector<Stmt*>& stmts) {
  Printer p;
  p.top(stmts);
  return p.out;
}

}  // namespace ojay
