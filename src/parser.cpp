#include "parser.h"

#include <algorithm>

namespace ojay {

const char* binop_str(BinOp op) {
  switch (op) {
    case BinOp::Add: return "+";
    case BinOp::Sub: return "-";
    case BinOp::Mul: return "*";
    case BinOp::Div: return "/";
    case BinOp::Mod: return "%";
    case BinOp::BitAnd: return "&";
    case BinOp::BitOr: return "|";
    case BinOp::BitXor: return "^";
    case BinOp::Shl: return "<<";
    case BinOp::Shr: return ">>";
    case BinOp::Rotl: return "<<<";
    case BinOp::Rotr: return ">>>";
    case BinOp::Eq: return "==";
    case BinOp::Ne: return "!=";
    case BinOp::Lt: return "<";
    case BinOp::Le: return "<=";
    case BinOp::Gt: return ">";
    case BinOp::Ge: return ">=";
    case BinOp::LogAnd: return "&&";
    case BinOp::LogOr: return "||";
  }
  return "?";
}

namespace {

// Directives that may follow a procedure header and that we accept but ignore.
bool is_ignored_proc_directive(const std::string& d) {
  return d == "no_debug" || d == "cpp_method" || d == "no_aoc" || d == "dump" || d == "intrinsic" ||
         d == "runtime_support";
}

class Parser {
 public:
  Parser(AstContext& ast, const SourceManager& sm, uint32_t file)
      : ast_(ast), sm_(sm), toks_(lex(sm, file)) {}

  // Each file starts in #scope_export; #scope_module and #scope_file apply to
  // the declarations after them, up to the next #scope_* directive.
  std::vector<Stmt*> parse_top_level() {
    std::vector<Stmt*> out;
    ScopeVis vis = ScopeVis::Export;
    while (!at(Tok::Eof)) {
      if (accept(Tok::Semi)) continue;
      if (at(Tok::Directive) &&
          (cur().text == "scope_file" || cur().text == "scope_export" || cur().text == "scope_module")) {
        vis = cur().text == "scope_file" ? ScopeVis::File : cur().text == "scope_module" ? ScopeVis::Module
                                                                                         : ScopeVis::Export;
        advance();
        continue;
      }
      Stmt* s = recovering_stmt(/*top_level=*/true);
      if (!s) continue;
      set_vis(s, vis);
      out.push_back(s);
    }
    return out;
  }

  // Error recovery (parse_file, while an ErrorSink is installed): a statement
  // that does not parse is reported and skipped up to its end (a ';', or the
  // '}' closing a block it opened, at the same nesting), and parsing goes on.
  // A declaration among them (`name :: ...`, `a, b := ...`) leaves its names
  // behind, declared as broken, so their uses make no errors of their own.
  bool recover_ = false;
  bool top_failing_ = false;  // the last top-level statement failed: the next failures there follow from it
  Stmt* recovering_stmt(bool top_level) {
    if (!recover_ || !error_sink()) return parse_stmt(top_level);
    size_t start = p_;
    try {
      Stmt* s = parse_stmt(top_level);
      // (A declaration ends a run of failures; a `return` there is part of a spilled body.)
      if (top_level && s && s->kind != NK::Return && s->kind != NK::Assign && s->kind != NK::If &&
          s->kind != NK::While && s->kind != NK::For && s->kind != NK::Block &&
          !(s->kind == NK::ExprStmt && static_cast<ExprStmt*>(s)->expr->kind != NK::Directive))
        top_failing_ = false;
      return s;
    } catch (const CompileError& e) {
      // (A run of top-level statements that fail one after the other is one
      // error: a missing '{' spills a body's statements to the top level.)
      if (!(top_level && top_failing_)) error_sink()->report(e, /*from_parser=*/true);
      if (top_level) top_failing_ = true;
      Decl* broken = broken_decl(start, top_level);
      p_ = std::max(p_, start);
      // What the statement opened and did not close yet: blocks ('b'), literals
      // `.{` ('l'), parentheses and brackets ('p'). A ';' ends it unless it is in
      // a block of its own (`#insert (break = { ... })`); the '}' that closes its
      // last block ends it too; a '}' that closes nothing is the enclosing block's.
      std::vector<char> open;
      auto step = [&](Tok k) {
        if (k == Tok::LBrace) open.push_back('b');
        else if (k == Tok::DotLBrace) open.push_back('l');
        else if (k == Tok::LParen || k == Tok::LBracket || k == Tok::DotLBracket) open.push_back('p');
        else if ((k == Tok::RParen || k == Tok::RBracket) && !open.empty() && open.back() == 'p') open.pop_back();
      };
      auto in_block = [&] { return std::find(open.begin(), open.end(), 'b') != open.end(); };
      for (size_t i = start; i < p_ && i < toks_.size(); ++i) {
        Tok k = toks_[i].kind;
        if (k == Tok::RBrace) {
          while (!open.empty() && open.back() == 'p') open.pop_back();
          if (!open.empty()) open.pop_back();
        } else {
          step(k);
        }
      }
      while (!at(Tok::Eof)) {
        Tok k = cur().kind;
        if (k == Tok::RBrace) {
          while (!open.empty() && open.back() == 'p') open.pop_back();
          if (open.empty()) break;  // the end of the enclosing block: its loop goes on from there
          char closed = open.back();
          open.pop_back();
          if (closed == 'b' && open.empty() && p_ > start) {
            advance();
            if (at(Tok::LBrace) || at(Tok::KwElse)) continue;  // more of the statement (`} else {`, `#modify {} {`)
            accept(Tok::Semi);
            break;
          }
        } else if (k == Tok::Semi && !in_block()) {
          advance();
          break;
        } else {
          step(k);
        }
        advance();
      }
      if (p_ == start && !at(Tok::Eof) && !(at(Tok::RBrace) && !top_level)) advance();  // (always move on)
      return broken;
    }
  }

  // The names a statement from token `start` declares, as a broken declaration (or null).
  Decl* broken_decl(size_t start, bool top_level) {
    size_t i = start;
    std::vector<DeclName> names;
    while (i < toks_.size() && toks_[i].kind == Tok::Ident) {
      names.push_back({toks_[i].text, toks_[i].loc});
      Tok next = i + 1 < toks_.size() ? toks_[i + 1].kind : Tok::Eof;
      if (next == Tok::Colon || next == Tok::ColonColon || next == Tok::ColonEq) {
        auto* d = ast_.make<Decl>(toks_[start].loc);
        d->names = std::move(names);
        d->is_const = next == Tok::ColonColon;
        d->is_global = top_level;
        d->broken = true;
        return d;
      }
      if (next != Tok::Comma) break;
      i += 2;
    }
    return nullptr;
  }

  static void set_vis(Stmt* s, ScopeVis vis) {
    s->vis = vis;
    if (s->kind == NK::StaticIf) {
      auto* si = static_cast<StaticIf*>(s);
      for (Stmt* x : si->then_s) set_vis(x, vis);
      for (Stmt* x : si->else_s) set_vis(x, vis);
    }
  }

 private:
  AstContext& ast_;
  const SourceManager& sm_;
  std::vector<Token> toks_;
  size_t p_ = 0;
  int poly_idents_ = 0;  // `$T` identifiers parsed so far

  // `$T` (the cursor is at '$'): an identifier that introduces a type variable.
  Ident* parse_poly_ident() {
    SourceLoc loc = expect(Tok::Dollar).loc;
    if (at(Tok::Dollar)) fail(loc, "'$$' is only allowed before a parameter name ($$x: int)");
    auto* id = ast_.make<Ident>(loc, expect_ident("type variable name after '$'"));
    id->poly = true;
    ++poly_idents_;
    return id;
  }

  // One parameter of a procedure or a polymorphic struct: [using] [$]name: T [= v] / name := v / name: ..T
  // `untyped_ok`: a short lambda's parameter may be just a name (`(x) => x * 2`);
  // its type comes from the procedure type the lambda is used as.
  Decl* parse_param(ProcLit* p, bool untyped_ok = false) {
    SourceLoc loc = cur().loc;
    auto* d = ast_.make<Decl>(loc);
    if (accept(Tok::KwUsing)) d->is_using = true;
    if (at(Tok::Dollar)) {
      advance();
      if (accept(Tok::Dollar)) {  // `$$x`: baked when the argument is a constant
        if (!p) fail(loc, "'$$' is only allowed on procedure parameters");
        d->auto_bake = true;
      } else {
        d->is_baked = true;
      }
    }
    d->names.push_back({expect_ident("parameter name"), loc});
    if (untyped_ok && (at(Tok::Comma) || at(Tok::RParen))) return d;
    if (accept(Tok::ColonEq)) {
      d->values.push_back(parse_expr());
    } else {
      expect(Tok::Colon, "after parameter name");
      if (accept(Tok::DotDot)) {
        if (!p) fail(loc, "a struct parameter cannot be variadic");
        d->is_vararg = true;
        p->variadic = true;
        if (at(Tok::RParen) || at(Tok::Comma)) {  // `args: ..`: C varargs (#foreign), of any type
          d->type_expr = ast_.make<Ident>(cur().loc, "Any");
          return d;
        }
      }
      d->type_expr = parse_type();
      if (accept(Tok::Eq)) d->values.push_back(parse_expr());
    }
    return d;
  }

  // ---- token helpers ----
  const Token& cur() const { return toks_[p_]; }
  const Token& peek(size_t o = 1) const { return toks_[std::min(p_ + o, toks_.size() - 1)]; }
  bool at(Tok k) const { return cur().kind == k; }
  bool at_directive(const char* name) const { return at(Tok::Directive) && cur().text == name; }
  const Token& advance() {
    const Token& t = toks_[p_];
    if (p_ + 1 < toks_.size()) ++p_;
    return t;
  }
  bool accept(Tok k) {
    if (at(k)) {
      advance();
      return true;
    }
    return false;
  }
  const Token& expect(Tok k, const char* what = nullptr) {
    if (!at(k)) {
      fail(cur().loc, "expected ", tok_name(k), what ? cat(" ", what) : std::string(), ", found ",
           describe(cur()));
    }
    return advance();
  }
  static std::string describe(const Token& t) {
    switch (t.kind) {
      case Tok::Ident: return "'" + t.text + "'";
      case Tok::Directive: return "'#" + t.text + "'";
      default: return tok_name(t.kind);
    }
  }
  std::string expect_ident(const char* what) {
    if (!at(Tok::Ident)) fail(cur().loc, "expected ", what, ", found ", describe(cur()));
    return advance().text;
  }

  // ---- statements ----

  Block* parse_block() {
    SourceLoc loc = expect(Tok::LBrace).loc;
    auto* b = ast_.make<Block>(loc);
    while (!at(Tok::RBrace)) {
      if (at(Tok::Eof)) fail(loc, "unterminated block (missing '}')");
      if (accept(Tok::Semi)) continue;
      if (Stmt* s = recovering_stmt(false)) b->stmts.push_back(s);
    }
    b->end = advance().loc;
    return b;
  }

  // The value of an `#insert (name = value)` option: a block, or one
  // statement written without its ';' (`break = break outer`, `continue =
  // count += 1`, `remove = #assert false`), which ends at the ',' or ')' that
  // closes the option. A statement is wrapped in a block.
  Block* parse_insert_option() {
    if (at(Tok::LBrace)) return parse_block();
    SourceLoc loc = cur().loc;
    size_t end = p_;
    for (int depth = 0; end < toks_.size(); ++end) {
      Tok k = toks_[end].kind;
      if (k == Tok::Eof) break;
      if (depth == 0 && (k == Tok::Comma || k == Tok::RParen)) break;
      if (k == Tok::LParen || k == Tok::LBracket || k == Tok::LBrace || k == Tok::DotLBrace || k == Tok::DotLBracket)
        ++depth;
      if (k == Tok::RParen || k == Tok::RBracket || k == Tok::RBrace) --depth;
    }
    if (end == p_) fail(loc, "expected a statement or a block for the #insert option, found ", describe(cur()));
    Token semi;
    semi.kind = Tok::Semi;
    semi.loc = toks_[end].loc;
    toks_.insert(toks_.begin() + (std::ptrdiff_t)end, semi);
    auto* b = ast_.make<Block>(loc);
    b->stmts.push_back(parse_stmt(false));
    if (p_ != end + 1) fail(cur().loc, "unexpected ", describe(cur()), " in the #insert option");
    return b;
  }

  // Statement used as the body of if/while/for: a block or a single statement.
  Stmt* parse_body() {
    if (at(Tok::LBrace)) return parse_block();
    return parse_stmt(false);
  }

  Stmt* parse_stmt(bool top_level) {
    SourceLoc loc = cur().loc;
    switch (cur().kind) {
      case Tok::LBrace:
        if (top_level) fail(loc, "unexpected block at top level");
        return parse_block();
      case Tok::KwIf:
        return parse_if();
      case Tok::KwIfx:
        if (!top_level) return parse_ifx_stmt();
        break;
      case Tok::KwWhile: {
        advance();
        Expr* c = parse_expr();
        accept(Tok::KwThen);
        Stmt* body = parse_body();
        return ast_.make<While>(loc, c, body);
      }
      case Tok::KwFor:
        return parse_for();
      case Tok::KwReturn: {
        advance();
        auto* r = ast_.make<Return>(loc);
        if (!at(Tok::Semi)) r->values = parse_expr_list();
        expect(Tok::Semi, "after return statement");
        return r;
      }
      case Tok::KwBreak:
      case Tok::KwContinue: {
        NK k = at(Tok::KwBreak) ? NK::Break : NK::Continue;
        advance();
        std::string label;
        if (at(Tok::Ident)) label = advance().text;
        expect(Tok::Semi);
        return ast_.make<BreakContinue>(k, loc, label);
      }
      case Tok::KwDefer: {
        advance();
        Stmt* body = parse_body();
        return ast_.make<Defer>(loc, body);
      }
      case Tok::KwUsing: {
        advance();
        if (at(Tok::Ident) && (peek().kind == Tok::Colon || peek().kind == Tok::ColonEq)) {
          if (top_level)
            fail(loc, "'using' on a global declaration is not supported; declare it, then write `using name;`");
          Stmt* s = parse_simple_stmt(false);  // using x := ...; / using x: T;
          auto* d = static_cast<Decl*>(s);
          if (d->is_const) fail(loc, "'using' needs a variable, not a constant");
          d->is_using = true;
          return d;
        }
        Expr* target = parse_expr();
        expect(Tok::Semi, "after 'using'");
        return ast_.make<UsingStmt>(loc, target);
      }
      case Tok::Directive:
        return parse_directive_stmt(top_level);
      case Tok::KwRemove: {  // `remove it;` in a for loop
        if (top_level) fail(loc, "'remove' is only allowed in a for loop");
        advance();
        std::string name = expect(Tok::Ident, "after 'remove' (the iterator to remove, e.g. remove it;)").text;
        expect(Tok::Semi, "after remove statement");
        return ast_.make<Remove>(loc, name);
      }
      case Tok::Ident:
        // `push_context ctx { ... }`. push_context is not a reserved word: it
        // starts the statement when an expression follows it.
        if (cur().text == "push_context") {
          Tok n = peek().kind;
          if (n == Tok::Ident || n == Tok::Backtick || n == Tok::DotLBrace || n == Tok::Directive ||
              n == Tok::LBrace || n == Tok::Star || n == Tok::Shl || n == Tok::LParen || n == Tok::KwCast ||
              n == Tok::KwXx || n == Tok::KwNull || n == Tok::Int || n == Tok::String || n == Tok::KwIfx) {
            if (top_level) fail(loc, "push_context is only allowed inside a procedure");
            advance();
            if (at(Tok::LBrace)) fail(cur().loc, "push_context needs a context: push_context ctx { ... }");
            Expr* ctx = parse_expr();
            if (!at(Tok::LBrace)) fail(cur().loc, "expected '{' after push_context ", "expression, found ", describe(cur()));
            Block* body = parse_block();
            return ast_.make<PushContext>(loc, ctx, body);
          }
        }
        break;
      case Tok::Backtick:
        if (top_level) fail(loc, "backtick names (`name) are only allowed in the body of an #expand macro");
        if (peek().kind == Tok::KwReturn || peek().kind == Tok::KwDefer) {
          advance();
          Stmt* st = parse_stmt(false);
          if (st->kind == NK::Return) static_cast<Return*>(st)->backtick = true;
          else static_cast<Defer*>(st)->backtick = true;
          st->loc = loc;
          return st;
        }
        if (peek().kind == Tok::KwBreak || peek().kind == Tok::KwContinue) {  // of the macro caller's loop
          advance();
          auto* bc = static_cast<BreakContinue*>(parse_stmt(false));
          bc->backtick = true;
          bc->loc = loc;
          return bc;
        }
        if (peek().kind == Tok::Ident &&
            (peek(2).kind == Tok::Colon || peek(2).kind == Tok::ColonColon || peek(2).kind == Tok::ColonEq)) {
          advance();  // `x := ...; declares x in the macro caller's scope
          auto* d = ast_.make<Decl>(loc);
          d->names.push_back({cur().text, cur().loc});
          advance();
          d->backtick = true;
          parse_decl_rest(d);
          return d;
        }
        break;
      default:
        break;
    }
    return parse_simple_stmt(top_level);
  }

  Stmt* parse_directive_stmt(bool top_level) {
    SourceLoc loc = cur().loc;
    const std::string d = cur().text;
    if (d == "import") {
      advance();
      skip_directive_modifiers();
      std::string name = expect(Tok::String, "module name").text;
      auto* im = ast_.make<Import>(loc, name);
      parse_import_args(im->args);
      expect(Tok::Semi);
      return im;
    }
    if (d == "module_parameters") {
      if (!top_level) fail(loc, "#module_parameters must be at the top level of a module");
      advance();
      auto* mp = ast_.make<ModuleParams>(loc);
      auto list = [&](std::vector<Decl*>& out) {
        expect(Tok::LParen, "after #module_parameters");
        while (!at(Tok::RParen)) {
          Decl* p = parse_param(nullptr);
          if (p->is_using || p->is_baked || p->auto_bake || p->is_vararg)
            fail(p->loc, "a module parameter is `NAME := value` or `NAME: T = value`");
          out.push_back(p);
          if (!accept(Tok::Comma)) break;
        }
        expect(Tok::RParen, "after the module parameters");
      };
      list(mp->module);
      if (at(Tok::LParen)) list(mp->program);
      if (accept(Tok::LBrace)) {  // declarations of the module that the defaults may use
        while (!at(Tok::RBrace)) {
          if (at(Tok::Eof)) fail(loc, "unterminated #module_parameters block (missing '}')");
          if (accept(Tok::Semi)) continue;
          mp->block.push_back(parse_stmt(true));
        }
        advance();
        accept(Tok::Semi);
        return mp;
      }
      expect(Tok::Semi, "after #module_parameters");
      return mp;
    }
    if (d == "load") {
      advance();
      std::string path = expect(Tok::String, "file path").text;
      expect(Tok::Semi);
      return ast_.make<Load>(loc, path);
    }
    if (d == "if") {
      advance();
      return parse_static_if(loc, top_level);
    }
    if (d == "asm") {  // `#asm { ... }` (the lexer made the block one String token)
      advance();
      if (top_level) fail(loc, "#asm is only allowed in a procedure body");
      if (!at(Tok::String)) fail(cur().loc, "expected '{' after #asm");
      const Token& t = advance();
      accept(Tok::Semi);
      return ast_.make<AsmStmt>(loc, t.text, t.loc);
    }
    if (d == "assert") {
      advance();
      Expr* c = parse_expr();
      auto* d = ast_.make<DirectiveExpr>(loc, "assert", c);
      if (accept(Tok::Comma)) d->message = parse_expr();  // shown when it fails
      expect(Tok::Semi);
      return ast_.make<ExprStmt>(loc, d);
    }
    if (d == "run") {
      // `#run expr;`: executed during compilation for its side effects.
      advance();
      RunModifiers mods = parse_run_modifiers(top_level, true);
      Expr* e;
      if (at(Tok::LBrace)) {  // `#run { ... }`: `#run () { ... }();`
        e = run_block();
        accept(Tok::Semi);
      } else {
        e = parse_expr();
        expect(Tok::Semi, "after #run statement");
      }
      auto* d = ast_.make<DirectiveExpr>(loc, "run", e);
      d->stallable = mods.stallable;
      d->host = mods.host;
      return ast_.make<ExprStmt>(loc, d);
    }
    if (d == "insert") {
      // `#insert expr;`: expr is a Code or string constant.
      advance();
      bool scope_given = false;
      Expr* scope_target = nullptr;
      parse_insert_modifiers(&scope_given, &scope_target);
      // `#insert (remove = { ... }, break = ..., continue = ...) body;` (for_expansion)
      Block* remove_code = nullptr;
      Block* break_code = nullptr;
      Block* continue_code = nullptr;
      auto option_name = [](Tok k) {
        return k == Tok::Ident || k == Tok::KwRemove || k == Tok::KwBreak || k == Tok::KwContinue;
      };
      if (at(Tok::LParen) && option_name(peek().kind) && peek(2).kind == Tok::Eq) {
        advance();
        while (!at(Tok::RParen)) {
          Token name = advance();
          expect(Tok::Eq);
          Block** slot = name.kind == Tok::KwRemove ? &remove_code : name.kind == Tok::KwBreak ? &break_code
                         : name.kind == Tok::KwContinue ? &continue_code : nullptr;
          if (!slot)
            fail(name.loc, "#insert (", name.text, " = ...): unknown option (the options are remove, break and "
                 "continue)");
          if (*slot) fail(name.loc, "#insert option '", name.kind == Tok::KwRemove ? "remove" : name.kind == Tok::KwBreak
                                                         ? "break" : "continue", "' is given twice");
          *slot = parse_insert_option();
          if (!accept(Tok::Comma)) break;
        }
        expect(Tok::RParen);
      }
      Expr* e;
      if (at(Tok::Arrow)) {
        e = parse_insert_generator(loc);
        accept(Tok::Semi);
      } else {
        e = parse_expr();
        expect(Tok::Semi, "after #insert statement");
      }
      auto* ins = ast_.make<Insert>(loc, e);
      ins->remove_code = remove_code;
      ins->break_code = break_code;
      ins->continue_code = continue_code;
      ins->insert_scope = scope_given;
      ins->scope_target = scope_target;
      return ins;
    }
    if (d == "add_context") {
      // `#add_context name: T = value;`: a member added to the Context struct.
      if (!top_level) fail(loc, "#add_context is only allowed at top level");
      advance();
      if (!at(Tok::Ident) || (peek().kind != Tok::Colon && peek().kind != Tok::ColonEq))
        fail(cur().loc, "#add_context needs a member declaration: #add_context name: Type = value;");
      Stmt* st = parse_simple_stmt(true);
      auto* decl = static_cast<Decl*>(st);
      if (decl->is_const) fail(loc, "#add_context needs a variable member, not a constant");
      decl->add_context = true;
      decl->loc = loc;
      return decl;
    }
    if (d == "through") fail(loc, "#through is only allowed at the end of an 'if ==' case");
    return parse_simple_stmt(top_level);
  }

  // `#run { statements }`: a call of a procedure with that body.
  Expr* run_block() {
    SourceLoc loc = cur().loc;
    auto* p = ast_.make<ProcLit>(loc);
    p->body = parse_block();
    return ast_.make<Call>(loc, p);
  }

  // `#run,stallable` (a top-level statement) and `#run,host` (in any order).
  struct RunModifiers {
    bool stallable = false;
    bool host = false;
  };
  RunModifiers parse_run_modifiers(bool top_level, bool statement) {
    RunModifiers m;
    while (at(Tok::Comma)) {
      const Token& name = peek();
      bool* flag = name.kind != Tok::Ident ? nullptr : name.text == "stallable" ? &m.stallable
                   : name.text == "host" ? &m.host : nullptr;
      if (!flag)
        fail(cur().loc, "#run,", name.kind == Tok::Ident ? name.text : "...",
             " is not supported (the modifiers are stallable and host)");
      if (*flag) fail(name.loc, "#run,", name.text, " is given twice");
      if (flag == &m.stallable && !(statement && top_level))
        fail(cur().loc, "#run,stallable is only allowed at top level");
      *flag = true;
      advance();
      advance();
    }
    if (m.stallable && m.host)
      fail(cur().loc, "#run,host cannot be stallable (a message loop reads the messages of the target's "
           "compilation, so it runs with the target's settings)");
    return m;
  }

  // `#insert,scope(target)` / `#insert,scope()`: sets *given and *target.
  void parse_insert_modifiers(bool* given, Expr** target) {
    if (!at(Tok::Comma)) return;
    if (!(peek().kind == Tok::Ident && peek().text == "scope"))
      fail(cur().loc, "#insert,", peek().kind == Tok::Ident ? peek().text : "...", " is not supported (only #insert,scope(...))");
    advance();
    advance();
    expect(Tok::LParen, "after #insert,scope");
    *given = true;
    if (!at(Tok::RParen)) *target = parse_expr();
    expect(Tok::RParen, "after #insert,scope(...");
  }
  void reject_insert_modifiers() {
    if (at(Tok::Comma)) fail(cur().loc, "#insert,scope is not allowed here (only in statements and expressions)");
  }

  // The operand of `#code` that is not a block: an expression, or one bare
  // statement (`#code x += 1`, `#code if a b();`, `#code n := 3`). The `;` that
  // ends a statement is left for the construct the #code is in.
  void parse_code_operand(CodeLit* c) {
    SourceLoc loc = cur().loc;
    bool decl = at(Tok::Ident) && (peek().kind == Tok::Colon || peek().kind == Tok::ColonEq ||
                                   peek().kind == Tok::ColonColon || peek().kind == Tok::Comma);
    switch (cur().kind) {
      case Tok::KwIf: case Tok::KwWhile: case Tok::KwFor: case Tok::KwReturn: case Tok::KwDefer:
      case Tok::KwBreak: case Tok::KwContinue: case Tok::KwUsing: case Tok::KwRemove:
        decl = true;
        break;
      default:
        break;
    }
    if (decl && !(at(Tok::Ident) && peek().kind == Tok::Comma && !looks_like_decl_names())) {
      Stmt* s = parse_stmt(false);
      if (p_ > 0 && toks_[p_ - 1].kind == Tok::Semi) --p_;
      c->code_block = ast_.make<Block>(loc);
      c->code_block->stmts.push_back(s);
      return;
    }
    std::vector<Expr*> lhs = parse_expr_list();
    if (is_assign_op(cur().kind)) {
      auto* a = ast_.make<Assign>(cur().loc, cur().kind);
      advance();
      a->lhs = std::move(lhs);
      a->rhs = parse_expr_list();
      c->code_block = ast_.make<Block>(loc);
      c->code_block->stmts.push_back(a);
      return;
    }
    if (lhs.size() != 1) fail(loc, "#code of a list of expressions (", lhs.size(), " values)");
    c->code_expr = lhs[0];
  }

  // At `a, b, ...`: whether the names end in ':' (a declaration of several names).
  bool looks_like_decl_names() const {
    size_t i = 0;
    while (peek(i).kind == Tok::Ident) {
      Tok next = peek(i + 1).kind;
      if (next == Tok::Colon || next == Tok::ColonColon || next == Tok::ColonEq) return true;
      if (next != Tok::Comma) return false;
      i += 2;
    }
    return false;
  }

  // `#insert -> string { body }` (the cursor is at '->'): short for
  // `#insert #run () -> string { body }()`.
  Expr* parse_insert_generator(SourceLoc loc) {
    auto* p = ast_.make<ProcLit>(expect(Tok::Arrow).loc);
    ReturnSpec r;
    r.loc = cur().loc;
    r.type_expr = parse_type();
    p->returns.push_back(r);
    p->name = "#insert";
    if (!at(Tok::LBrace)) fail(cur().loc, "expected '{' after #insert -> ", "type, found ", describe(cur()));
    p->body = parse_block();
    return ast_.make<DirectiveExpr>(loc, "run", ast_.make<Call>(loc, p));
  }

  // `#import "M"` arguments: `(A = 1, B = 2)` (module parameters) and a second
  // list `(C = true)` (program parameters).
  void parse_import_args(ImportArgs& args) {
    if (!at(Tok::LParen)) return;
    args.given = true;
    auto list = [&](std::vector<ImportArg>& out, std::string* key) {
      expect(Tok::LParen);
      size_t start = p_;
      while (!at(Tok::RParen)) {
        ImportArg a;
        a.loc = cur().loc;
        a.name = expect_ident("module parameter name");
        expect(Tok::Eq, "after the module parameter's name (#import \"M\"(NAME = value))");
        a.value = parse_expr();
        for (auto& o : out)
          if (o.name == a.name) fail(a.loc, "module parameter '", a.name, "' is given twice");
        out.push_back(a);
        if (!accept(Tok::Comma)) break;
      }
      if (key)
        for (size_t i = start; i < p_; ++i) {
          const Token& t = toks_[i];
          *key += std::to_string((int)t.kind) + ":" + t.text + ":" + std::to_string((uint64_t)t.ival) + ":" +
                  std::to_string(t.fval) + " ";
        }
      expect(Tok::RParen, "after the module parameters");
    };
    list(args.module, &args.key);
    if (at(Tok::LParen)) list(args.program, &args.program_key);
  }

  void skip_directive_modifiers() {
    // #import,dir "..." / #import,file "..."  (we only support module names)
    while (accept(Tok::Comma)) expect_ident("directive modifier");
  }

  StaticIf* parse_static_if(SourceLoc loc, bool top_level) {
    auto* s = ast_.make<StaticIf>(loc, parse_expr());
    auto parse_branch = [&](std::vector<Stmt*>& out) {
      if (at(Tok::LBrace)) {
        advance();
        while (!at(Tok::RBrace)) {
          if (at(Tok::Eof)) fail(loc, "unterminated #if block");
          if (accept(Tok::Semi)) continue;
          out.push_back(parse_stmt(top_level));
        }
        advance();
      } else {
        out.push_back(parse_stmt(top_level));
      }
    };
    accept(Tok::KwThen);
    parse_branch(s->then_s);
    if (accept(Tok::KwElse)) {
      if (at_directive("if")) {
        SourceLoc l2 = advance().loc;
        s->else_s.push_back(parse_static_if(l2, top_level));
      } else {
        parse_branch(s->else_s);
      }
    }
    return s;
  }

  // `ifx c then x = 1 else x = 2;`: an ifx whose branches assign is an if statement.
  // Without assignments it is an ifx expression used as a statement.
  Stmt* parse_ifx_stmt() {
    SourceLoc loc = expect(Tok::KwIfx).loc;
    Expr* cond = parse_expr();
    accept(Tok::KwThen);
    // One branch: an expression, or an assignment (returned in *assign).
    auto branch = [&](Assign** assign) -> Expr* {
      SourceLoc bl = cur().loc;
      std::vector<Expr*> lhs = parse_expr_list();
      if (is_assign_op(cur().kind)) {
        auto* a = ast_.make<Assign>(cur().loc, cur().kind);
        advance();
        a->lhs = std::move(lhs);
        a->rhs = parse_expr_list();
        *assign = a;
        return nullptr;
      }
      if (lhs.size() != 1) fail(bl, "expected '=' after expression list");
      return lhs[0];
    };
    Assign* then_a = nullptr;
    Assign* else_a = nullptr;
    Expr* then_e = branch(&then_a);
    expect(Tok::KwElse, "in 'ifx' expression");
    Expr* else_e = branch(&else_a);
    expect(Tok::Semi, "after 'ifx' statement");
    if (!then_a && !else_a) return ast_.make<ExprStmt>(loc, ast_.make<Ifx>(loc, cond, then_e, else_e));
    auto as_stmt = [&](Assign* a, Expr* e) -> Stmt* { return a ? (Stmt*)a : ast_.make<ExprStmt>(e->loc, e); };
    return ast_.make<If>(loc, cond, as_stmt(then_a, then_e), as_stmt(else_a, else_e));
  }

  Stmt* parse_if() {
    SourceLoc loc = expect(Tok::KwIf).loc;
    bool complete = false;
    if (at_directive("complete")) {
      advance();
      complete = true;
    }
    Expr* cond = parse_expr();
    if (at(Tok::EqEq) && peek().kind == Tok::LBrace) {
      advance();
      advance();
      auto* sw = ast_.make<Switch>(loc, cond);
      sw->complete = complete;
      while (!at(Tok::RBrace)) {
        if (at(Tok::Semi)) {
          advance();
          continue;
        }
        if (!at(Tok::KwCase)) fail(cur().loc, "expected 'case' inside 'if ==' block, found ", describe(cur()));
        SwitchCase c;
        c.loc = advance().loc;
        if (!at(Tok::Semi)) c.values = parse_expr_list();
        expect(Tok::Semi, "after case value");
        while (!at(Tok::KwCase) && !at(Tok::RBrace)) {
          if (at(Tok::Eof)) fail(loc, "unterminated 'if ==' block");
          if (accept(Tok::Semi)) continue;
          if (at_directive("through")) {
            advance();
            expect(Tok::Semi);
            c.fallthrough = true;
            if (!at(Tok::KwCase)) fail(cur().loc, "#through must be the last statement of a case");
            continue;
          }
          c.body.push_back(parse_stmt(false));
        }
        sw->cases.push_back(std::move(c));
      }
      advance();
      return sw;
    }
    accept(Tok::KwThen);
    Stmt* then_s = parse_body();
    Stmt* else_s = nullptr;
    if (accept(Tok::KwElse)) else_s = parse_body();
    return ast_.make<If>(loc, cond, then_s, else_s);
  }

  Stmt* parse_for() {
    SourceLoc loc = expect(Tok::KwFor).loc;
    auto* f = ast_.make<For>(loc);
    for (;;) {
      if (accept(Tok::Lt)) f->reverse = true;
      else if (accept(Tok::Star)) f->by_pointer = true;
      else if (accept(Tok::Shl)) {  // `for <<` is not a thing, but `<*` lexes fine; guard anyway
        fail(loc, "unexpected '<<' after 'for'");
      } else break;
    }
    if (at(Tok::Ident) && peek().kind == Tok::Colon) {
      f->it_name = advance().text;
      advance();
      f->named = true;
    } else if (at(Tok::Ident) && peek().kind == Tok::Comma && peek(2).kind == Tok::Ident &&
               peek(3).kind == Tok::Colon) {
      f->it_name = advance().text;
      advance();
      f->index_name = advance().text;
      advance();
      f->named = true;
    }
    Expr* e = parse_expr();
    if (accept(Tok::DotDot)) {
      f->range_lo = e;
      f->range_hi = parse_expr();
    } else {
      f->iterable = e;
    }
    f->body = parse_body();
    return f;
  }

  bool is_assign_op(Tok k) const {
    switch (k) {
      case Tok::Eq: case Tok::PlusEq: case Tok::MinusEq: case Tok::StarEq: case Tok::SlashEq:
      case Tok::PercentEq: case Tok::AmpEq: case Tok::PipeEq: case Tok::CaretEq: case Tok::ShlEq:
      case Tok::ShrEq: case Tok::RotlEq: case Tok::RotrEq:
        return true;
      default:
        return false;
    }
  }

  // `operator + :: ...`: the operator's name ("operator+") when the cursor is
  // at one, else empty. Advances past the operator symbol.
  std::string parse_operator_name() {
    if (!(at(Tok::Ident) && cur().text == "operator")) return "";
    size_t n = 0;
    std::string sym;
    auto tok_text = [](Tok k) -> const char* {
      switch (k) {
        case Tok::Plus: return "+"; case Tok::Minus: return "-"; case Tok::Star: return "*";
        case Tok::Slash: return "/"; case Tok::Percent: return "%"; case Tok::Amp: return "&";
        case Tok::Pipe: return "|"; case Tok::Caret: return "^"; case Tok::Shl: return "<<";
        case Tok::Shr: return ">>"; case Tok::EqEq: return "=="; case Tok::NotEq: return "!=";
        case Tok::Lt: return "<"; case Tok::LtEq: return "<="; case Tok::Gt: return ">";
        case Tok::GtEq: return ">="; case Tok::PlusEq: return "+="; case Tok::MinusEq: return "-=";
        case Tok::StarEq: return "*="; case Tok::SlashEq: return "/="; case Tok::PercentEq: return "%=";
        case Tok::AmpEq: return "&="; case Tok::PipeEq: return "|="; case Tok::CaretEq: return "^=";
        case Tok::ShlEq: return "<<="; case Tok::ShrEq: return ">>=";
        case Tok::Rotl: return "<<<"; case Tok::Rotr: return ">>>";
        case Tok::RotlEq: return "<<<="; case Tok::RotrEq: return ">>>=";
        default: return nullptr;
      }
    };
    if (peek(1).kind == Tok::Star && peek(2).kind == Tok::LBracket && peek(3).kind == Tok::RBracket) {
      sym = "*[]";
      n = 3;
    } else if (peek(1).kind == Tok::LBracket && peek(2).kind == Tok::RBracket) {
      sym = peek(3).kind == Tok::Eq ? "[]=" : "[]";
      n = peek(3).kind == Tok::Eq ? 3 : 2;
    } else if (const char* t = tok_text(peek(1).kind)) {
      sym = t;
      n = 1;
    } else {
      return "";
    }
    if (peek(n + 1).kind != Tok::ColonColon) return "";
    advance();
    for (size_t i = 0; i < n; ++i) advance();
    return "operator" + sym;
  }

  // Declarations, assignments and expression statements.
  Stmt* parse_simple_stmt(bool top_level) {
    SourceLoc loc = cur().loc;
    {
      std::string op = parse_operator_name();
      if (!op.empty()) {
        auto* d = ast_.make<Decl>(loc);
        d->names.push_back({op, loc});
        d->is_global = top_level;
        parse_decl_rest(d);
        if (d->values.size() != 1 || d->values[0]->kind != NK::ProcLit)
          fail(loc, "'", op, "' must be a procedure");
        return d;
      }
    }
    // Look for `name, name, ... :`.
    {
      size_t i = 0;
      bool ok = false;
      while (peek(i).kind == Tok::Ident) {
        Tok next = peek(i + 1).kind;
        if (next == Tok::Colon || next == Tok::ColonColon || next == Tok::ColonEq) {
          ok = true;
          break;
        }
        if (next != Tok::Comma) break;
        i += 2;
      }
      if (ok) {
        auto* d = ast_.make<Decl>(loc);
        for (;;) {
          DeclName n{cur().text, cur().loc};
          advance();
          d->names.push_back(n);
          if (!accept(Tok::Comma)) break;
        }
        d->is_global = top_level;
        parse_decl_rest(d);
        return d;
      }
    }
    if (top_level) fail(loc, "expected a declaration at top level, found ", describe(cur()));

    std::vector<Expr*> lhs = parse_expr_list();
    if (is_assign_op(cur().kind)) {
      auto* a = ast_.make<Assign>(cur().loc, cur().kind);
      advance();
      a->lhs = std::move(lhs);
      a->rhs = parse_expr_list();
      expect(Tok::Semi, "after assignment");
      return a;
    }
    if (lhs.size() != 1) fail(loc, "expected '=' or ':' after expression list");
    expect(Tok::Semi, "after expression");
    return ast_.make<ExprStmt>(loc, lhs[0]);
  }

  static bool ends_with_block(Expr* e) {
    if (!e) return false;
    if (e->kind == NK::ProcLit) return static_cast<ProcLit*>(e)->body != nullptr;
    // A here-string ends with its terminator line; a ';' after it is optional.
    if (e->kind == NK::StringLit) return static_cast<StringLit*>(e)->here_string;
    if (e->kind == NK::CodeLit) return static_cast<CodeLit*>(e)->code_block != nullptr;
    return e->kind == NK::StructDef || e->kind == NK::EnumDef;
  }

  // `member` (a struct member): `#align N` may follow the type or the value.
  void parse_decl_rest(Decl* d, bool member = false) {
    (void)member;
    auto align = [&] {
      if (!at_directive("align")) return;
      SourceLoc loc = advance().loc;
      if (d->align) fail(loc, "a member can only have one #align");
      d->align = parse_unary();
    };
    // `#no_reset`: after the type or the value.
    auto no_reset = [&] {
      if (!at_directive("no_reset")) return;
      SourceLoc nl = advance().loc;
      if (!d->is_global || d->is_const || member) fail(nl, "#no_reset is only allowed on global variables");
      d->no_reset = true;
    };
    if (accept(Tok::ColonColon)) {
      d->is_const = true;
      d->values = parse_expr_list();
      align();  // rejected below
    } else if (accept(Tok::ColonEq)) {
      d->values = parse_expr_list();
      align();
    } else {
      expect(Tok::Colon);
      d->type_expr = parse_type();
      align();
      no_reset();
      if (accept(Tok::Eq)) {
        if (accept(Tok::TripleDash)) d->uninit = true;
        else d->values = parse_expr_list();
      } else if (accept(Tok::Colon)) {
        d->is_const = true;
        d->values = parse_expr_list();
      }
      if (!d->is_const && !d->uninit && !d->values.empty()) align();
    }
    if (at_directive("elsewhere")) {  // `x: T #elsewhere lib "symbol";`
      SourceLoc el = advance().loc;
      if (!d->is_global || d->is_const || member || !d->type_expr || !d->values.empty() || d->uninit)
        fail(el, "#elsewhere declares a global variable with a type and no value: name: T #elsewhere [library] [\"symbol\"];");
      if (d->names.size() != 1) fail(el, "#elsewhere declares one variable at a time");
      d->elsewhere = true;
      if (at(Tok::Ident)) d->elsewhere_lib = ast_.make<Ident>(cur().loc, advance().text);
      if (at(Tok::String)) d->elsewhere_name = advance().text;
    }
    no_reset();
    if (d->no_reset && d->is_const) fail(d->loc, "#no_reset is only allowed on global variables");
    if (at_directive("align")) fail(cur().loc, "#align must follow the type or the value");
    if (d->is_const && d->align) fail(d->align->loc, "#align is not allowed on a constant");
    if (!d->values.empty() && ends_with_block(d->values.back())) {
      accept(Tok::Semi);
    } else {
      expect(Tok::Semi, "after declaration");
    }
    for (Expr* v : d->values) {
      if (v->kind == NK::ProcLit && d->names.size() == 1) static_cast<ProcLit*>(v)->name = d->names[0].name;
      // `add :: (a, b) => a + b;`: a constant lambda's untyped parameters are polymorphic,
      // each with a type variable of its own (`a: $a_Type`).
      if (v->kind == NK::ProcLit && d->is_const) {
        auto* p = static_cast<ProcLit*>(v);
        if (!p->lambda) continue;
        for (Decl* pd : p->params) {
          if (pd->type_expr || !pd->values.empty()) continue;
          auto* id = ast_.make<Ident>(pd->loc, pd->names[0].name + "_Type");
          id->poly = true;
          pd->type_expr = id;
          p->is_poly = true;
        }
      }
    }
  }

  // ---- expressions ----

  std::vector<Expr*> parse_expr_list() {
    std::vector<Expr*> v;
    v.push_back(parse_expr());
    while (accept(Tok::Comma)) v.push_back(parse_expr());
    return v;
  }

  Expr* parse_expr() { return parse_binary(1); }

  static int precedence(Tok k, BinOp& op) {
    switch (k) {
      case Tok::OrOr: op = BinOp::LogOr; return 1;
      case Tok::AndAnd: op = BinOp::LogAnd; return 2;
      case Tok::EqEq: op = BinOp::Eq; return 3;
      case Tok::NotEq: op = BinOp::Ne; return 3;
      case Tok::Lt: op = BinOp::Lt; return 3;
      case Tok::LtEq: op = BinOp::Le; return 3;
      case Tok::Gt: op = BinOp::Gt; return 3;
      case Tok::GtEq: op = BinOp::Ge; return 3;
      case Tok::Pipe: op = BinOp::BitOr; return 4;
      case Tok::Caret: op = BinOp::BitXor; return 5;
      case Tok::Amp: op = BinOp::BitAnd; return 6;
      case Tok::Shl: op = BinOp::Shl; return 7;
      case Tok::Shr: op = BinOp::Shr; return 7;
      case Tok::Rotl: op = BinOp::Rotl; return 7;
      case Tok::Rotr: op = BinOp::Rotr; return 7;
      case Tok::Plus: op = BinOp::Add; return 8;
      case Tok::Minus: op = BinOp::Sub; return 8;
      case Tok::Star: op = BinOp::Mul; return 9;
      case Tok::Slash: op = BinOp::Div; return 9;
      case Tok::Percent: op = BinOp::Mod; return 9;
      default: return 0;
    }
  }

  Expr* parse_binary(int min_prec) {
    Expr* lhs = parse_unary();
    for (;;) {
      BinOp op;
      int prec = precedence(cur().kind, op);
      if (prec == 0 || prec < min_prec) return lhs;
      // `if x == {` starts a switch; leave the `==` for parse_if.
      if (cur().kind == Tok::EqEq && peek().kind == Tok::LBrace) return lhs;
      SourceLoc loc = advance().loc;
      Expr* rhs = parse_binary(prec + 1);
      lhs = ast_.make<Binary>(loc, op, lhs, rhs);
    }
  }

  Expr* parse_unary() {
    SourceLoc loc = cur().loc;
    switch (cur().kind) {
      case Tok::Minus: advance(); return ast_.make<Unary>(loc, UnOp::Neg, parse_unary());
      case Tok::Plus: advance(); return ast_.make<Unary>(loc, UnOp::Plus, parse_unary());
      case Tok::Bang: advance(); return ast_.make<Unary>(loc, UnOp::Not, parse_unary());
      case Tok::Tilde: advance(); return ast_.make<Unary>(loc, UnOp::BitNot, parse_unary());
      case Tok::Star: advance(); return ast_.make<Unary>(loc, UnOp::AddrOf, parse_unary());
      case Tok::Shl: advance(); return ast_.make<Unary>(loc, UnOp::Deref, parse_unary());
      case Tok::KwXx: advance(); return ast_.make<AutoCast>(loc, parse_unary());
      case Tok::KwCast: {
        advance();
        bool trunc = false, no_check = false;
        // cast,trunc(T) / cast,no_check(T)
        while (accept(Tok::Comma)) {
          std::string m = expect_ident("cast modifier");
          if (m == "trunc") trunc = true;
          else if (m == "no_check") no_check = true;
          else fail(loc, "unknown cast modifier '", m, "'");
        }
        expect(Tok::LParen, "after 'cast'");
        Expr* t = parse_type();
        expect(Tok::RParen, "after cast type");
        auto* c = ast_.make<Cast>(loc, t, parse_unary());
        c->truncate = trunc;
        c->no_check = no_check;
        return c;
      }
      case Tok::KwInline: {  // `inline f(x)`: inline this call
        advance();
        Expr* e = parse_unary();
        if (e->kind == NK::ProcLit) static_cast<ProcLit*>(e)->always_inline = true;
        else if (e->kind == NK::Call) static_cast<Call*>(e)->force_inline = true;
        else fail(loc, "'inline' must be followed by a procedure call or a procedure");
        return e;
      }
      default:
        return parse_postfix(parse_primary());
    }
  }

  Expr* parse_postfix(Expr* e) {
    for (;;) {
      SourceLoc loc = cur().loc;
      switch (cur().kind) {
        case Tok::LParen: {
          advance();
          auto* c = ast_.make<Call>(loc, e);
          c->loc = e->loc;
          parse_args(c->args, Tok::RParen);
          e = c;
          break;
        }
        case Tok::LBracket: {
          advance();
          Expr* idx = parse_expr();
          expect(Tok::RBracket);
          e = ast_.make<Index>(loc, e, idx);
          break;
        }
        case Tok::Dot: {
          advance();
          SourceLoc nl = cur().loc;
          std::string name = expect_ident("member name after '.'");
          e = ast_.make<Member>(loc, e, name);
          static_cast<Member*>(e)->name_loc = nl;
          break;
        }
        case Tok::DotStar:
          advance();
          e = ast_.make<Unary>(loc, UnOp::Deref, e);
          break;
        case Tok::DotLBrace: {
          advance();
          auto* s = ast_.make<StructLit>(e->loc, e);
          parse_args(s->args, Tok::RBrace);
          e = s;
          break;
        }
        case Tok::DotLBracket: {
          advance();
          auto* a = ast_.make<ArrayLit>(e->loc, e);
          parse_array_elems(a);
          e = a;
          break;
        }
        default:
          return e;
      }
    }
  }

  void parse_args(std::vector<Arg>& args, Tok close) {
    while (!at(close)) {
      Arg a;
      if (at(Tok::Ident) && peek().kind == Tok::Eq) {
        a.name = cur().text;
        a.name_loc = cur().loc;
        advance();
        advance();
      }
      if (close == Tok::RParen && at(Tok::DotDot)) {  // `f(..array)`
        advance();
        a.spread = true;
      }
      a.value = parse_expr();
      args.push_back(a);
      if (!accept(Tok::Comma)) break;
    }
    expect(close);
  }

  void parse_array_elems(ArrayLit* a) {
    while (!at(Tok::RBracket)) {
      a->elems.push_back(parse_expr());
      if (!accept(Tok::Comma)) break;
    }
    expect(Tok::RBracket);
  }

  // Decides whether the '(' at the cursor starts a procedure literal.
  bool looks_like_proc_lit() const {
    size_t i = 0;
    int depth = 0;
    // find matching paren
    for (;; ++i) {
      Tok k = peek(i).kind;
      if (k == Tok::Eof) return false;
      if (k == Tok::LParen) ++depth;
      else if (k == Tok::RParen && --depth == 0) break;
    }
    Tok after = peek(i + 1).kind;
    if (after == Tok::FatArrow) return true;  // a short lambda: `(x) => ...`, `() => ...`
    if (i == 1) {
      // `()` followed by a body, return type or directive
      return after == Tok::LBrace || after == Tok::Arrow || after == Tok::Directive;
    }
    Tok first = peek(1).kind;
    if (first == Tok::Dollar || first == Tok::KwUsing) return true;
    if (first == Tok::Ident) {
      Tok second = peek(2).kind;
      if (second == Tok::Colon || second == Tok::ColonEq) return true;
      // `(a, b: int)`
      if (second == Tok::Comma) {
        size_t j = 1;
        while (peek(j).kind == Tok::Ident && peek(j + 1).kind == Tok::Comma) j += 2;
        return peek(j).kind == Tok::Ident && peek(j + 1).kind == Tok::Colon;
      }
    }
    return false;
  }

  Expr* parse_primary() {
    const Token& t = cur();
    SourceLoc loc = t.loc;
    switch (t.kind) {
      case Tok::Int: {
        auto v = t.ival;
        advance();
        return ast_.make<IntLit>(loc, v);
      }
      case Tok::Float: {
        double v = t.fval;
        int bits = t.float_bits;
        advance();
        auto* f = ast_.make<FloatLit>(loc, v);
        f->bits = bits;
        return f;
      }
      case Tok::String: {
        std::string s = t.text;
        advance();
        return ast_.make<StringLit>(loc, s);
      }
      case Tok::KwTrue: advance(); return ast_.make<BoolLit>(loc, true);
      case Tok::KwFalse: advance(); return ast_.make<BoolLit>(loc, false);
      case Tok::KwNull: advance(); return ast_.make<NullLit>(loc);
      case Tok::Ident: {
        std::string n = t.text;
        if (peek().kind == Tok::FatArrow) {  // `x => x * 2`: a lambda with one untyped parameter
          auto* p = ast_.make<ProcLit>(loc);
          auto* d = ast_.make<Decl>(loc);
          d->names.push_back({n, loc});
          p->params.push_back(d);
          advance();
          parse_lambda_body(p);
          return p;
        }
        advance();
        return ast_.make<Ident>(loc, n);
      }
      case Tok::LParen: {
        if (looks_like_proc_lit()) return parse_proc_lit();
        advance();
        Expr* e = parse_expr();
        expect(Tok::RParen);
        return e;
      }
      case Tok::DotLBrace: {
        advance();
        auto* s = ast_.make<StructLit>(loc, nullptr);
        parse_args(s->args, Tok::RBrace);
        return s;
      }
      case Tok::DotLBracket: {
        advance();
        auto* a = ast_.make<ArrayLit>(loc, nullptr);
        parse_array_elems(a);
        return a;
      }
      case Tok::Dot: {
        advance();
        SourceLoc nl = cur().loc;
        std::string name = expect_ident("enum member name after '.'");
        auto* m = ast_.make<Member>(loc, nullptr, name);
        m->name_loc = nl;
        return m;
      }
      case Tok::LBracket:
        return parse_type();
      case Tok::KwStruct:
      case Tok::KwUnion:
        return parse_struct();
      case Tok::KwEnum:
      case Tok::KwEnumFlags:
        return parse_enum();
      case Tok::KwIfx: {
        advance();
        Expr* c = parse_expr();
        accept(Tok::KwThen);
        Expr* a = parse_expr();
        expect(Tok::KwElse, "in 'ifx' expression");
        Expr* b = parse_expr();
        return ast_.make<Ifx>(loc, c, a, b);
      }
      case Tok::Dollar:
        return parse_poly_ident();
      case Tok::Backtick: {
        advance();
        auto* id = ast_.make<Ident>(loc, expect_ident("name after '`'"));
        id->backtick = true;
        return id;
      }
      case Tok::Directive:
        return parse_directive_expr();
      default:
        fail(loc, "expected an expression, found ", describe(t));
    }
  }

  Expr* parse_directive_expr() {
    SourceLoc loc = cur().loc;
    std::string d = advance().text;
    if (d == "char") {
      const Token& s = expect(Tok::String, "after #char");
      if (s.text.size() != 1) fail(loc, "#char expects a single-character string");
      return ast_.make<IntLit>(loc, (unsigned char)s.text[0]);
    }
    if (d == "string") {
      std::string s = expect(Tok::String).text;
      auto* lit = ast_.make<StringLit>(loc, s);
      lit->here_string = true;
      return lit;
    }
    if (d == "type") return parse_type_directive(loc);
    if (d == "this" || d == "Context") return ast_.make<DirectiveExpr>(loc, d, nullptr);
    if (d == "system_library" || d == "library") {
      skip_directive_modifiers();
      std::string n = expect(Tok::String, "library name").text;
      return ast_.make<LibraryExpr>(loc, n, d == "system_library");
    }
    if (d == "line") return ast_.make<IntLit>(loc, loc.line);
    if (d == "file") return ast_.make<StringLit>(loc, sm_.get(loc.file).path);
    if (d == "import") {
      skip_directive_modifiers();
      std::string n = expect(Tok::String, "module name").text;
      auto* x = ast_.make<DirectiveExpr>(loc, "import:" + n, nullptr);
      parse_import_args(x->import_args);
      return x;
    }
    if (d == "run") {
      RunModifiers mods = parse_run_modifiers(false, false);
      auto* d = ast_.make<DirectiveExpr>(loc, "run", at(Tok::LBrace) ? run_block() : parse_unary());
      d->host = mods.host;
      return d;
    }
    if (d == "code") {
      auto* c = ast_.make<CodeLit>(loc);
      if (at(Tok::Comma)) fail(cur().loc, "#code,", peek().kind == Tok::Ident ? peek().text : "...",
                               " is not supported yet");
      if (at(Tok::LBrace)) c->code_block = parse_block();
      else parse_code_operand(c);
      return c;
    }
    if (d == "insert") {
      bool scope_given = false;
      Expr* scope_target = nullptr;
      parse_insert_modifiers(&scope_given, &scope_target);
      DirectiveExpr* x;
      if (at(Tok::Arrow)) x = ast_.make<DirectiveExpr>(loc, "insert", parse_insert_generator(loc));
      else x = ast_.make<DirectiveExpr>(loc, "insert", parse_unary());
      x->insert_scope = scope_given;
      x->scope_target = scope_target;
      return x;
    }
    if (d == "caller_location" || d == "caller_code" || d == "compile_time")
      return ast_.make<DirectiveExpr>(loc, d, nullptr);
    if (d == "filepath") {  // the directory of this file, with a trailing '/'
      std::string p = sm_.get(loc.file).path;
      size_t slash = p.find_last_of('/');
      return ast_.make<StringLit>(loc, slash == std::string::npos ? std::string("./") : p.substr(0, slash + 1));
    }
    if (d == "procedure_name") {  // `#procedure_name()`: the name of the enclosing procedure
      if (accept(Tok::LParen)) expect(Tok::RParen, "#procedure_name takes no arguments");
      return ast_.make<DirectiveExpr>(loc, d, nullptr);
    }
    if (d == "exists") {  // `#exists(name)`: whether `name` (or `Module.name`) is declared
      expect(Tok::LParen, "after #exists");
      Expr* x = parse_expr();
      expect(Tok::RParen, "after #exists's operand");
      return ast_.make<DirectiveExpr>(loc, d, x);
    }
    if (d == "location") {
      expect(Tok::LParen, "after #location");
      Expr* x = parse_expr();
      expect(Tok::RParen, "after #location's operand");
      return ast_.make<DirectiveExpr>(loc, d, x);
    }
    if (d == "bake_arguments" || d == "bake_constants") {  // `#bake_arguments f(a = 1)`: a new procedure
      Expr* x = parse_postfix(parse_primary());
      if (x->kind != NK::Call) fail(x->loc, "#", d, " expects a call-like list of arguments: #", d, " f(name = value)");
      return ast_.make<DirectiveExpr>(loc, d, x);
    }
    if (d == "procedure_of_call") {  // `#procedure_of_call(f(x))`: the procedure that call would call
      expect(Tok::LParen, "after #procedure_of_call");
      Expr* x = parse_expr();
      expect(Tok::RParen, "after #procedure_of_call's call");
      if (x->kind != NK::Call) fail(x->loc, "#procedure_of_call expects a call: #procedure_of_call(f(x))");
      return ast_.make<DirectiveExpr>(loc, d, x);
    }
    if (d == "modify" || d == "expand") fail(loc, "#", d, " must follow a procedure's parameter list");
    fail(loc, "unknown directive '#", d, "' in expression");
  }

  // ---- types ----

  Expr* parse_type() {
    SourceLoc loc = cur().loc;
    switch (cur().kind) {
      case Tok::Star:
        advance();
        return ast_.make<PtrType>(loc, parse_type());
      case Tok::LBracket: {
        advance();
        if (accept(Tok::RBracket)) return ast_.make<ArrType>(loc, ArrayKind::View, nullptr, parse_type());
        if (at(Tok::DotDot) && peek().kind == Tok::RBracket) {
          advance();
          advance();
          return ast_.make<ArrType>(loc, ArrayKind::Dynamic, nullptr, parse_type());
        }
        Expr* n = parse_expr();
        expect(Tok::RBracket, "after array size");
        return ast_.make<ArrType>(loc, ArrayKind::Fixed, n, parse_type());
      }
      case Tok::LParen:
        return parse_proc_type();
      case Tok::Directive:
        if (cur().text == "type") {
          advance();
          return parse_type_directive(loc);
        }
        if (cur().text == "this" || cur().text == "Context") {
          std::string name = advance().text;
          return ast_.make<DirectiveExpr>(loc, std::move(name), nullptr);
        }
        fail(loc, "unexpected directive '#", cur().text, "' in type");
      case Tok::Dollar: {
        Ident* id = parse_poly_ident();
        if (accept(Tok::Slash)) {  // `$T/X` or `$T/interface X`
          if (at(Tok::Ident) && cur().text == "interface" && peek().kind == Tok::Ident) {
            advance();
            id->constraint_interface = true;
          }
          id->constraint = parse_type();
        }
        return id;
      }
      case Tok::KwStruct:
      case Tok::KwUnion:
        return parse_struct();
      case Tok::KwEnum:
      case Tok::KwEnumFlags:
        return parse_enum();
      case Tok::Ident: {
        Expr* e = ast_.make<Ident>(loc, advance().text);
        // Module-qualified names (Module.Type)
        while (at(Tok::Dot) && peek().kind == Tok::Ident) {
          SourceLoc l2 = advance().loc;
          SourceLoc nl = cur().loc;
          e = ast_.make<Member>(l2, e, advance().text);
          static_cast<Member*>(e)->name_loc = nl;
        }
        // A polymorphic struct instance: Vector(float, 3)
        if (at(Tok::LParen)) {
          advance();
          auto* c = ast_.make<Call>(e->loc, e);
          parse_args(c->args, Tok::RParen);
          return c;
        }
        return e;
      }
      default:
        fail(loc, "expected a type, found ", describe(cur()));
    }
  }

  // After `#type`: a type, or `#type,distinct T` (a distinct type).
  Expr* parse_type_directive(SourceLoc loc) {
    if (accept(Tok::Comma)) {
      std::string m = at(Tok::Ident) ? cur().text : "";
      if (m == "distinct" || m == "isa") {
        advance();
        return ast_.make<DirectiveExpr>(loc, m, parse_type());
      }
      fail(cur().loc, "unknown #type modifier ", describe(cur()), " (expected 'distinct' or 'isa')");
    }
    return parse_type();
  }

  Expr* parse_proc_type() {
    auto* pt = ast_.make<ProcTypeExpr>(expect(Tok::LParen).loc);
    while (!at(Tok::RParen)) {
      // Optional parameter name.
      if (at(Tok::Ident) && peek().kind == Tok::Colon) {
        advance();
        advance();
      }
      if (at(Tok::DotDot)) {
        if (pt->vararg >= 0) fail(cur().loc, "a procedure type can have only one variadic parameter");
        SourceLoc vloc = advance().loc;
        pt->vararg = (int)pt->params.size();
        Expr* elem = (at(Tok::RParen) || at(Tok::Comma)) ? ast_.make<Ident>(vloc, "Any") : parse_type();
        pt->params.push_back(ast_.make<ArrType>(vloc, ArrayKind::View, nullptr, elem));
      } else {
        pt->params.push_back(parse_type());
      }
      if (!accept(Tok::Comma)) break;
    }
    expect(Tok::RParen);
    if (accept(Tok::Arrow)) {
      if (at(Tok::LParen) && !looks_like_proc_type_return()) {
        advance();
        while (!at(Tok::RParen)) {
          if (at(Tok::Ident) && peek().kind == Tok::Colon) {
            advance();
            advance();
          }
          pt->returns.push_back(parse_type());
          if (!accept(Tok::Comma)) break;
        }
        expect(Tok::RParen);
      } else {
        pt->returns.push_back(parse_type());
      }
    }
    while (at(Tok::Directive)) {
      if (cur().text == "c_call") {
        if (pt->c_call) break;  // a second #c_call belongs to an enclosing procedure type
        pt->c_call = true;
      } else if (!is_ignored_proc_directive(cur().text)) break;
      advance();
    }
    return pt;
  }

  // Whether the '(' at the cursor is closed by a ')' followed by `k`.
  bool paren_followed_by(Tok k) const {
    size_t i = 0;
    int depth = 0;
    for (;; ++i) {
      Tok t = peek(i).kind;
      if (t == Tok::Eof) return false;
      if (t == Tok::LParen) ++depth;
      else if (t == Tok::RParen && --depth == 0) break;
    }
    return peek(i + 1).kind == k;
  }

  // In `-> (...)`, distinguishes a parenthesized return list from a procedure type
  // being returned: `-> (int) -> int`, `-> ()`, `-> (...) #c_call #c_call/#foreign`.
  bool looks_like_proc_type_return() const {
    if (peek(1).kind == Tok::RParen) return true;  // `-> ()` is always a proc type (return lists are non-empty)
    size_t i = 0;
    int depth = 0;
    for (;; ++i) {
      Tok k = peek(i).kind;
      if (k == Tok::Eof) return false;
      if (k == Tok::LParen) ++depth;
      else if (k == Tok::RParen && --depth == 0) break;
    }
    const Token& after = peek(i + 1);
    if (after.kind == Tok::Arrow) return true;
    if (after.kind == Tok::Directive && after.text == "c_call") {
      const Token& next = peek(i + 2);
      return next.kind == Tok::Directive && (next.text == "c_call" || next.text == "foreign");
    }
    return false;
  }

  ProcLit* parse_proc_lit() {
    // A short lambda's parameters may leave out their types: `(a, b) => a + b`.
    bool short_lambda = paren_followed_by(Tok::FatArrow);
    size_t header = p_;
    auto* p = ast_.make<ProcLit>(expect(Tok::LParen).loc);
    int polys = poly_idents_;
    while (!at(Tok::RParen)) {
      Decl* d = parse_param(p, short_lambda);
      if (d->is_baked || d->auto_bake) p->is_poly = true;
      p->params.push_back(d);
      if (!accept(Tok::Comma)) break;
    }
    expect(Tok::RParen);
    if (poly_idents_ != polys) p->is_poly = true;
    polys = poly_idents_;
    if (accept(Tok::Arrow)) parse_returns(p);
    if (poly_idents_ != polys) p->poly_returns = true;
    // Trailing directives.
    while (at(Tok::Directive)) {
      const std::string d = cur().text;
      SourceLoc loc = advance().loc;
      if (d == "foreign") {
        p->is_foreign = true;
        p->c_call = true;
        if (at(Tok::Ident)) p->foreign_lib = ast_.make<Ident>(cur().loc, advance().text);
        if (at(Tok::String)) p->foreign_name = advance().text;
      } else if (d == "c_call") {
        p->c_call = true;
      } else if (d == "no_context") {
        p->no_context = true;
      } else if (d == "program_export") {
        p->program_export = true;
        if (at(Tok::String)) p->export_name = advance().text;
      } else if (d == "symmetric") {
        p->symmetric = true;
      } else if (d == "deprecated") {
        p->deprecated = true;
        if (at(Tok::String)) p->deprecated_note = advance().text;
      } else if (d == "no_abc") {
        p->no_abc = true;
      } else if (d == "must") {
        if (p->returns.empty()) fail(loc, "#must is only allowed on a procedure that returns a value");
        p->must = true;
      } else if (d == "expand") {
        p->is_macro = true;
      } else if (d == "modify") {
        if (p->modify) fail(loc, "a procedure can only have one #modify block");
        if (!at(Tok::LBrace)) fail(cur().loc, "expected '{' after #modify, found ", describe(cur()));
        p->modify = parse_block();
      } else if (d == "compiler") {
        p->is_compiler = true;
      } else if (d == "no_call") {
        p->no_call = true;
      } else if (d == "entry_point") {
        p->entry_point = true;
      } else if (d == "elsewhere") {  // defined by another object, with ojay's calling convention
        p->elsewhere = true;
        if (at(Tok::Ident)) p->foreign_lib = ast_.make<Ident>(cur().loc, advance().text);
        if (at(Tok::String)) p->foreign_name = advance().text;
      } else if (!is_ignored_proc_directive(d)) {
        fail(loc, "unknown procedure directive '#", d, "'");
      }
    }
    if (p->is_macro && p->is_foreign) fail(p->loc, "an #expand macro cannot be #foreign");
    if (at(Tok::FatArrow)) {
      if (p->is_foreign) fail(cur().loc, "a #foreign procedure has no body ('=>')");
      parse_lambda_body(p);
      return p;
    }
    p->notes = notes_since(header);  // `f :: () @note { ... }`
    if (p->entry_point && at(Tok::Semi)) {  // `start :: () #entry_point;`: calls main
      auto* call = ast_.make<Call>(p->loc, ast_.make<Ident>(p->loc, "main"));
      p->body = ast_.make<Block>(p->loc);
      if (p->returns.empty()) {
        p->body->stmts.push_back(ast_.make<ExprStmt>(p->loc, call));
      } else {
        auto* r = ast_.make<Return>(p->loc);
        r->values.push_back(call);
        p->body->stmts.push_back(r);
      }
      return p;
    }
    if (!p->is_foreign && !p->elsewhere) {
      if (!at(Tok::LBrace)) fail(cur().loc, "expected procedure body, found ", describe(cur()));
      p->body = parse_block();
    }
    return p;
  }

  // After a lambda's parameters: `=> expression` or `=> { statements }`.
  void parse_lambda_body(ProcLit* p) {
    expect(Tok::FatArrow);
    p->lambda = true;
    if (at(Tok::LBrace)) p->body = parse_block();
    else p->short_expr = parse_expr();
  }

  void parse_returns(ProcLit* p) {
    // Named or parenthesized returns: -> (a: int, b: float)
    if (at(Tok::LParen) && !looks_like_proc_type_return()) {
      advance();
      while (!at(Tok::RParen)) {
        ReturnSpec r;
        r.loc = cur().loc;
        if (at(Tok::Ident) && peek().kind == Tok::Colon) {
          r.name = advance().text;
          advance();
        }
        r.type_expr = parse_type();
        p->returns.push_back(r);
        if (!accept(Tok::Comma)) break;
      }
      expect(Tok::RParen);
      return;
    }
    // Unparenthesized list; names are allowed here too: -> found: bool, index: int
    for (;;) {
      ReturnSpec r;
      r.loc = cur().loc;
      if (at(Tok::Ident) && peek().kind == Tok::Colon) {
        r.name = advance().text;
        advance();
      }
      r.type_expr = parse_type();
      p->returns.push_back(r);
      if (!accept(Tok::Comma)) break;
    }
  }

  // The notes (@name) on the tokens from index `from` up to the cursor.
  std::vector<std::string> notes_since(size_t from) const {
    std::vector<std::string> out;
    for (size_t i = from; i < p_; ++i) out.insert(out.end(), toks_[i].notes.begin(), toks_[i].notes.end());
    return out;
  }

  StructDef* parse_struct() {
    auto* s = ast_.make<StructDef>(cur().loc);
    s->is_union = at(Tok::KwUnion);
    size_t header = p_;
    advance();
    if (accept(Tok::LParen)) {  // struct ($T: Type, $N: int): a polymorphic struct
      while (!at(Tok::RParen)) {
        Decl* d = parse_param(nullptr);
        if (d->is_using) fail(d->loc, "'using' is not allowed on a struct parameter");
        d->is_baked = true;  // struct parameters are always compile-time values
        s->params.push_back(d);
        if (!accept(Tok::Comma)) break;
      }
      expect(Tok::RParen, "after struct parameters");
      if (s->params.empty()) fail(s->loc, "a parameterized struct needs at least one parameter");
    }
    auto reject_align = [&] {
      if (at_directive("align"))
        fail(cur().loc, "#align cannot be applied to a struct (in Jai it has no effect there); "
             "put #align on its members");
    };
    while (at(Tok::Directive)) {
      if (cur().text == "modify") {
        SourceLoc mloc = advance().loc;
        if (s->params.empty()) fail(mloc, "#modify is only allowed on polymorphic structs");
        if (s->modify) fail(mloc, "a struct can only have one #modify block");
        if (!at(Tok::LBrace)) fail(cur().loc, "expected '{' after #modify, found ", describe(cur()));
        s->modify = parse_block();
        continue;
      }
      reject_align();
      if (cur().text == "no_padding") {
        if (s->is_union) fail(cur().loc, "#no_padding is for structs (a union's members do not follow each other)");
        s->no_padding = true;
      }
      // #type_info_none etc. are accepted and ignored
      advance();
    }
    s->notes = notes_since(header);  // `struct @note {`
    expect(Tok::LBrace, "to begin struct body");
    while (!at(Tok::RBrace)) {
      if (at(Tok::Eof)) fail(s->loc, "unterminated struct body (missing '}')");
      if (accept(Tok::Semi)) continue;
      size_t start = p_;
      Decl* m = parse_struct_member();
      m->notes = notes_since(start);  // `x: int @note;`
      s->members.push_back(m);
    }
    advance();
    for (auto& n : toks_[p_ - 1].notes) s->notes.push_back(n);  // `struct { ... } @note`
    reject_align();
    return s;
  }

 public:
  // One member declaration of a struct body (or `#insert expr;`).
  Decl* parse_struct_member() {
    if (at_directive("align")) fail(cur().loc, "#align must follow a member's type: name: T #align N;");
    SourceLoc loc = cur().loc;
    auto* d = ast_.make<Decl>(loc);
    if (at_directive("as")) {  // `#as [using] name: T;`: the struct converts to T
      advance();
      d->is_as = true;
      if (!at(Tok::KwUsing) && !(at(Tok::Ident) && peek().kind == Tok::Colon))
        fail(cur().loc, "#as must be followed by a member declaration (#as [using] name: T;)");
    }
    if (at_directive("place")) {  // `#place m;`: the next members start at m's offset
      advance();
      d->place_name = expect_ident("member name after #place");
      expect(Tok::Semi, "after #place");
      return d;
    }
    if (at_directive("insert")) {  // members made at compile time
      advance();
      reject_insert_modifiers();
      if (at(Tok::Arrow)) {
        d->insert = parse_insert_generator(d->loc);
        accept(Tok::Semi);
        return d;
      }
      d->insert = parse_expr();
      expect(Tok::Semi, "after #insert");
      return d;
    }
    if (accept(Tok::KwUsing)) d->is_using = true;
    if (at(Tok::KwStruct) || at(Tok::KwUnion)) {  // anonymous member: `union { a: u32; b: f32; }`
      if (d->is_using) fail(loc, "expected a member name after 'using'");
      d->names.push_back({"", loc});
      d->type_expr = parse_struct();
      return d;
    }
    for (;;) {
      SourceLoc nl = cur().loc;
      d->names.push_back({expect_ident("member name"), nl});
      if (!accept(Tok::Comma)) break;
    }
    parse_decl_rest(d, /*member=*/true);
    if (d->is_const && d->is_using) fail(loc, "'using' is not allowed on a struct constant");
    return d;
  }

  // The whole file as statements (an inserted string).
  std::vector<Stmt*> parse_statements(bool top_level) {
    std::vector<Stmt*> out;
    while (!at(Tok::Eof)) {
      if (accept(Tok::Semi)) continue;
      out.push_back(parse_stmt(top_level));
    }
    return out;
  }

  // The whole file as one expression (an inserted string).
  Expr* parse_whole_expr() {
    Expr* e = parse_expr();
    accept(Tok::Semi);
    if (!at(Tok::Eof)) fail(cur().loc, "expected the end of the inserted expression, found ", describe(cur()));
    return e;
  }

  // The whole file as struct members (an inserted string).
  std::vector<Decl*> parse_struct_members() {
    std::vector<Decl*> out;
    while (!at(Tok::Eof)) {
      if (accept(Tok::Semi)) continue;
      out.push_back(parse_struct_member());
    }
    return out;
  }

 private:

  EnumDef* parse_enum() {
    auto* e = ast_.make<EnumDef>(cur().loc);
    e->is_flags = at(Tok::KwEnumFlags);
    size_t header = p_;
    advance();
    if (!at(Tok::LBrace)) e->base_type = parse_type();
    while (at(Tok::Directive)) advance();  // #specified etc.
    e->notes = notes_since(header);  // `enum u8 @note {`
    expect(Tok::LBrace, "to begin enum body");
    while (!at(Tok::RBrace)) {
      if (accept(Tok::Semi)) continue;
      EnumMemberDef m;
      m.loc = cur().loc;
      size_t start = p_;
      m.name = expect_ident("enum member name");
      if (accept(Tok::ColonColon)) m.value = parse_expr();
      m.notes = notes_since(start);
      expect(Tok::Semi, "after enum member");
      e->members.push_back(m);
    }
    advance();
    return e;
  }
};

}  // namespace

std::vector<Stmt*> parse_file(AstContext& ast, const SourceManager& sm, uint32_t file_id) {
  if (!error_sink()) {
    Parser p(ast, sm, file_id);
    return p.parse_top_level();
  }
  try {  // (recovering: an error in the file's tokens loses the file)
    Parser p(ast, sm, file_id);
    p.recover_ = true;
    return p.parse_top_level();
  } catch (const CompileError& e) {
    error_sink()->report(e, /*from_parser=*/true);
    return {};
  }
}

std::vector<Stmt*> parse_source_stmts(AstContext& ast, const SourceManager& sm, uint32_t file_id, bool top_level) {
  Parser p(ast, sm, file_id);
  return top_level ? p.parse_top_level() : p.parse_statements(false);
}

Expr* parse_source_expr(AstContext& ast, const SourceManager& sm, uint32_t file_id) {
  Parser p(ast, sm, file_id);
  return p.parse_whole_expr();
}

std::vector<Decl*> parse_source_members(AstContext& ast, const SourceManager& sm, uint32_t file_id) {
  Parser p(ast, sm, file_id);
  return p.parse_struct_members();
}

}  // namespace ojay
