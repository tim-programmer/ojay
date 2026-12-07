// ojay-lsp: a language server (LSP over stdio) for Jai, on ojay's front end.
//
// The editor's buffers are checked as programs: the configured main files,
// else each open file that no other checked program loads. Each check runs in
// a child process (fork), so a crash, a #run that prints, or a slow program
// cannot disturb the server; a change while one runs restarts it. The child
// sends its EditorAnalysis (driver.h) back as JSON. What it offers: see
// docs/lsp.md.
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <llvm/Support/FileSystem.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/Path.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "driver.h"

#ifndef OJAY_VERSION
#define OJAY_VERSION "0.1.0"
#endif

namespace json = llvm::json;
using Clock = std::chrono::steady_clock;

namespace ojay {
namespace {

// ---------------------------------------------------------------- the analysis as JSON (child -> server)

json::Value loc_json(const EditorLocation& l) { return json::Array{l.file, l.line, l.col, l.len}; }
EditorLocation loc_from(const json::Value* v) {
  EditorLocation l;
  const json::Array* a = v ? v->getAsArray() : nullptr;
  if (!a || a->size() != 4) return l;
  l.file = (*a)[0].getAsString().value_or("").str();
  l.line = (uint32_t)(*a)[1].getAsInteger().value_or(0);
  l.col = (uint32_t)(*a)[2].getAsInteger().value_or(0);
  l.len = (uint32_t)(*a)[3].getAsInteger().value_or(0);
  return l;
}

json::Value symbol_json(const EditorSymbol& s) {
  json::Array children;
  for (auto& c : s.children) children.push_back(symbol_json(c));
  return json::Object{{"n", s.name}, {"d", s.detail}, {"k", s.kind}, {"at", loc_json(s.at)}, {"c", std::move(children)}};
}
EditorSymbol symbol_from(const json::Object& o) {
  EditorSymbol s;
  s.name = o.getString("n").value_or("").str();
  s.detail = o.getString("d").value_or("").str();
  s.kind = (int)o.getInteger("k").value_or(0);
  s.at = loc_from(o.get("at"));
  if (auto* c = o.getArray("c"))
    for (auto& x : *c)
      if (auto* xo = x.getAsObject()) s.children.push_back(symbol_from(*xo));
  return s;
}

json::Value name_json(const EditorName& n) {
  json::Object o{{"n", n.name}, {"d", n.detail}, {"k", n.kind}};
  if (n.type >= 0) o["t"] = n.type;
  if (!n.at.file.empty()) o["at"] = loc_json(n.at);
  if (n.is_proc) {
    json::Array params;
    for (auto& p : n.params) params.push_back(p);
    o["p"] = std::move(params);
  }
  return o;
}
EditorName name_from(const json::Object& o) {
  EditorName n;
  n.name = o.getString("n").value_or("").str();
  n.detail = o.getString("d").value_or("").str();
  n.kind = (int)o.getInteger("k").value_or(0);
  n.type = (int)o.getInteger("t").value_or(-1);
  n.at = loc_from(o.get("at"));
  if (auto* p = o.getArray("p")) {
    n.is_proc = true;
    for (auto& x : *p) n.params.push_back(x.getAsString().value_or("").str());
  }
  return n;
}
json::Array names_json(const std::vector<EditorName>& v) {
  json::Array a;
  for (auto& n : v) a.push_back(name_json(n));
  return a;
}
std::vector<EditorName> names_from(const json::Array* a) {
  std::vector<EditorName> v;
  if (a)
    for (auto& x : *a)
      if (auto* o = x.getAsObject()) v.push_back(name_from(*o));
  return v;
}

std::string analysis_to_json(const EditorAnalysis& a) {
  json::Array files, diags, refs, syms;
  for (auto& f : a.files) files.push_back(f);
  for (auto& d : a.diagnostics) diags.push_back(json::Object{{"at", loc_json(d.at)}, {"e", d.error}, {"m", d.message}});
  for (auto& r : a.refs) refs.push_back(json::Array{loc_json(r.at), loc_json(r.def), r.hover, r.token, r.mods});
  for (auto& s : a.symbols) syms.push_back(symbol_json(s));
  json::Array procs, units, types;
  for (auto& p : a.procs)
    procs.push_back(json::Object{{"s", loc_json(p.start)}, {"e", loc_json(p.end)}, {"n", names_json(p.names)}});
  for (auto& u : a.units) units.push_back(names_json(u));
  for (auto& t : a.types) types.push_back(json::Object{{"m", names_json(t.members)}, {"el", t.elem}});
  json::Object file_unit;
  for (auto& [f, u] : a.file_unit) file_unit[f] = u;
  json::Array hints, expansions;
  for (auto& h : a.hints) hints.push_back(json::Array{loc_json(h.at), h.label, h.kind, h.pad_left, h.pad_right});
  for (auto& e : a.expansions) expansions.push_back(json::Array{loc_json(e.at), e.title, e.text});
  json::Value v = json::Object{{"files", std::move(files)}, {"diagnostics", std::move(diags)},
                               {"refs", std::move(refs)}, {"symbols", std::move(syms)},
                               {"procs", std::move(procs)}, {"units", std::move(units)},
                               {"types", std::move(types)}, {"file_unit", std::move(file_unit)},
                               {"hints", std::move(hints)}, {"expansions", std::move(expansions)}};
  std::string out;
  llvm::raw_string_ostream os(out);
  os << v;
  return out;
}

std::optional<EditorAnalysis> analysis_from_json(const std::string& text) {
  auto parsed = json::parse(text);
  if (!parsed) {
    llvm::consumeError(parsed.takeError());
    return std::nullopt;
  }
  const json::Object* o = parsed->getAsObject();
  if (!o) return std::nullopt;
  EditorAnalysis a;
  if (auto* f = o->getArray("files"))
    for (auto& x : *f) a.files.push_back(x.getAsString().value_or("").str());
  if (auto* d = o->getArray("diagnostics"))
    for (auto& x : *d)
      if (auto* xo = x.getAsObject())
        a.diagnostics.push_back({loc_from(xo->get("at")), xo->getBoolean("e").value_or(true),
                                 xo->getString("m").value_or("").str()});
  if (auto* r = o->getArray("refs"))
    for (auto& x : *r)
      if (auto* xa = x.getAsArray(); xa && xa->size() == 5)
        a.refs.push_back({loc_from(&(*xa)[0]), loc_from(&(*xa)[1]), (*xa)[2].getAsString().value_or("").str(),
                          (int)(*xa)[3].getAsInteger().value_or(-1), (int)(*xa)[4].getAsInteger().value_or(0)});
  if (auto* s = o->getArray("symbols"))
    for (auto& x : *s)
      if (auto* xo = x.getAsObject()) a.symbols.push_back(symbol_from(*xo));
  if (auto* ps = o->getArray("procs"))
    for (auto& x : *ps)
      if (auto* xo = x.getAsObject()) a.procs.push_back({loc_from(xo->get("s")), loc_from(xo->get("e")), names_from(xo->getArray("n"))});
  if (auto* us = o->getArray("units"))
    for (auto& x : *us) a.units.push_back(names_from(x.getAsArray()));
  if (auto* ts = o->getArray("types"))
    for (auto& x : *ts)
      if (auto* xo = x.getAsObject()) a.types.push_back({names_from(xo->getArray("m")), (int)xo->getInteger("el").value_or(-1)});
  if (auto* fu = o->getObject("file_unit"))
    for (auto& [k, v] : *fu) a.file_unit[k.str()] = (int)v.getAsInteger().value_or(0);
  if (auto* hs = o->getArray("hints"))
    for (auto& x : *hs)
      if (auto* xa = x.getAsArray(); xa && xa->size() == 5)
        a.hints.push_back({loc_from(&(*xa)[0]), (*xa)[1].getAsString().value_or("").str(),
                           (int)(*xa)[2].getAsInteger().value_or(0), (*xa)[3].getAsBoolean().value_or(false),
                           (*xa)[4].getAsBoolean().value_or(false)});
  if (auto* es = o->getArray("expansions"))
    for (auto& x : *es)
      if (auto* xa = x.getAsArray(); xa && xa->size() == 3)
        a.expansions.push_back({loc_from(&(*xa)[0]), (*xa)[1].getAsString().value_or("").str(),
                                (*xa)[2].getAsString().value_or("").str()});
  return a;
}

// ---------------------------------------------------------------- paths and URIs

std::string absolute(const std::string& p) {
  llvm::SmallString<256> abs(p);
  llvm::sys::fs::make_absolute(abs);
  llvm::sys::path::remove_dots(abs, true);
  return std::string(abs);
}

std::string uri_to_path(const std::string& uri) {
  std::string s = uri.rfind("file://", 0) == 0 ? uri.substr(7) : uri;
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
      out += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
      i += 2;
    } else {
      out += s[i];
    }
  }
  return absolute(out);
}

std::string path_to_uri(const std::string& path) {
  static const char* hex = "0123456789ABCDEF";
  std::string out = "file://";
  for (unsigned char c : path) {
    if (isalnum(c) || strchr("/-._~", c)) out += (char)c;
    else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

bool read_whole_file(const std::string& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream ss;
  ss << in.rdbuf();
  out = ss.str();
  return true;
}

// ---------------------------------------------------------------- the server

bool ident_char(char c) { return isalnum((unsigned char)c) || c == '_' || (unsigned char)c >= 0x80; }

class Server {
 public:
  Server(const TargetDesc* target, std::vector<std::string> args, std::vector<std::string> mains)
      : target_(target), args_(std::move(args)) {
    for (auto& m : mains) mains_.push_back(absolute(m));
  }

  int run() {
    signal(SIGPIPE, SIG_IGN);
    for (;;) {
      std::vector<pollfd> fds = {{0, POLLIN, 0}};
      if (child_fd_ >= 0) fds.push_back({child_fd_, POLLIN, 0});
      int timeout = -1;
      if (check_due_) {
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(*check_due_ - Clock::now()).count();
        timeout = (int)std::max<long long>(0, ms);
      }
      int n = poll(fds.data(), fds.size(), timeout);
      if (n < 0) {
        if (errno == EINTR) continue;
        return 1;
      }
      if (fds[0].revents & (POLLIN | POLLHUP)) {
        if (!read_input()) return exit_code();
        while (auto msg = next_message()) {
          handle(*msg);
          if (exit_now_) return exit_code();
        }
      }
      if (child_fd_ >= 0 && fds.size() > 1 && (fds[1].revents & (POLLIN | POLLHUP))) read_child();
      if (check_due_ && Clock::now() >= *check_due_ && child_pid_ < 0) {
        check_due_.reset();
        plan_checks();
        if (queue_.empty()) publish();
        else start_next_check();
      }
    }
  }

 private:
  const TargetDesc* target_;
  std::vector<std::string> args_;   // compiler options (before the main file)
  std::vector<std::string> mains_;  // configured main programs (absolute); empty: open files
  bool utf8_ = false;               // positions in UTF-8 (negotiated), else UTF-16
  bool shutdown_ = false, exit_now_ = false;

  struct Doc {
    std::string text;
    std::string uri;
    int64_t version = 0;
  };
  std::map<std::string, Doc> docs_;  // open documents by absolute path
  struct Checked {
    EditorAnalysis a;
    std::map<std::string, int64_t> versions;  // the open documents' versions it saw
  };
  std::map<std::string, Checked> analyses_;  // by the main file checked
  std::map<std::string, int64_t> child_versions_;
  std::set<std::string> published_;  // files with diagnostics shown

  std::string in_;  // bytes read from the client, not yet handled
  std::optional<Clock::time_point> check_due_;
  std::vector<std::string> queue_;  // main files still to check in this round
  pid_t child_pid_ = -1;
  int child_fd_ = -1;
  std::string child_root_, child_out_;

  int exit_code() const { return shutdown_ ? 0 : 1; }

  // ---------------------------------------------------------------- JSON-RPC

  bool read_input() {
    char buf[65536];
    ssize_t n = read(0, buf, sizeof buf);
    if (n < 0 && errno == EINTR) return true;
    if (n <= 0) return false;
    in_.append(buf, (size_t)n);
    return true;
  }

  std::optional<json::Value> next_message() {
    for (;;) {
      size_t end = in_.find("\r\n\r\n");
      if (end == std::string::npos) return std::nullopt;
      size_t length = 0;
      bool have = false;
      std::istringstream headers(in_.substr(0, end));
      std::string line;
      while (std::getline(headers, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (strncasecmp(line.c_str(), "Content-Length:", 15) == 0) {
          length = (size_t)std::stoul(line.substr(15));
          have = true;
        }
      }
      if (!have) {  // a frame without a length: drop its headers
        in_.erase(0, end + 4);
        continue;
      }
      if (in_.size() < end + 4 + length) return std::nullopt;
      std::string body = in_.substr(end + 4, length);
      in_.erase(0, end + 4 + length);
      auto parsed = json::parse(body);
      if (!parsed) {
        llvm::consumeError(parsed.takeError());
        send(json::Object{{"jsonrpc", "2.0"}, {"id", nullptr},
                          {"error", json::Object{{"code", -32700}, {"message", "parse error"}}}});
        continue;
      }
      return std::move(*parsed);
    }
  }

  void send(const json::Value& v) {
    std::string body;
    llvm::raw_string_ostream os(body);
    os << v;
    os.flush();
    std::string frame = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    size_t off = 0;
    while (off < frame.size()) {
      ssize_t n = write(1, frame.data() + off, frame.size() - off);
      if (n < 0) {
        if (errno == EINTR) continue;
        return;
      }
      off += (size_t)n;
    }
  }
  void reply(const json::Value& id, json::Value result) {
    send(json::Object{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}});
  }
  void reply_error(const json::Value& id, int code, const std::string& message) {
    send(json::Object{{"jsonrpc", "2.0"}, {"id", id}, {"error", json::Object{{"code", code}, {"message", message}}}});
  }
  void notify(const std::string& method, json::Value params) {
    send(json::Object{{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}});
  }

  // ---------------------------------------------------------------- requests and notifications

  void handle(const json::Value& msg) {
    const json::Object* o = msg.getAsObject();
    if (!o) return;
    std::string method = o->getString("method").value_or("").str();
    const json::Value* id = o->get("id");
    const json::Object* params = o->getObject("params");
    static const json::Object empty;
    const json::Object& p = params ? *params : empty;
    if (method.empty()) return;  // a response to a request of ours (none are made)

    if (method == "initialize") return initialize(*id, p);
    if (method == "initialized") return;
    if (method == "shutdown") {
      shutdown_ = true;
      return reply(*id, nullptr);
    }
    if (method == "exit") {
      if (child_pid_ > 0) kill(child_pid_, SIGKILL);
      exit_now_ = true;
      return;
    }
    if (method == "textDocument/didOpen") {
      if (auto* td = p.getObject("textDocument")) {
        std::string uri = td->getString("uri").value_or("").str();
        docs_[uri_to_path(uri)] = {td->getString("text").value_or("").str(), uri, td->getInteger("version").value_or(0)};
        schedule();
      }
      return;
    }
    if (method == "textDocument/didChange") {
      auto* td = p.getObject("textDocument");
      auto* changes = p.getArray("contentChanges");
      if (td && changes && !changes->empty()) {
        std::string path = uri_to_path(td->getString("uri").value_or("").str());
        if (auto* last = changes->back().getAsObject()) docs_[path].text = last->getString("text").value_or("").str();
        docs_[path].version = td->getInteger("version").value_or(docs_[path].version + 1);
        schedule();
      }
      return;
    }
    if (method == "textDocument/didClose") {
      if (auto* td = p.getObject("textDocument")) {
        docs_.erase(uri_to_path(td->getString("uri").value_or("").str()));
        schedule();
      }
      return;
    }
    if (method == "textDocument/didSave") return schedule();
    if (method == "textDocument/hover") return hover(*id, p);
    if (method == "textDocument/definition") return definition(*id, p);
    if (method == "textDocument/documentSymbol") return document_symbols(*id, p);
    if (method == "textDocument/completion") return completion(*id, p);
    if (method == "textDocument/signatureHelp") return signature_help(*id, p);
    if (method == "textDocument/references") return references(*id, p);
    if (method == "textDocument/prepareRename") return prepare_rename(*id, p);
    if (method == "textDocument/rename") return rename(*id, p);
    if (method == "textDocument/semanticTokens/full") return semantic_tokens(*id, p);
    if (method == "textDocument/inlayHint") return inlay_hints(*id, p);
    if (method == "ojay/expansion") return expansion_request(*id, p);
    if (id) reply_error(*id, -32601, "method not supported: " + method);  // (notifications are ignored)
  }

  void initialize(const json::Value& id, const json::Object& p) {
    if (auto* caps = p.getObject("capabilities"))
      if (auto* general = caps->getObject("general"))
        if (auto* encodings = general->getArray("positionEncodings"))
          for (auto& e : *encodings)
            if (e.getAsString() == "utf-8") utf8_ = true;
    std::string root;
    if (auto r = p.getString("rootUri")) root = uri_to_path(r->str());
    // initializationOptions: {"target": "arm32", "args": ["-I", "modules"], "mainFiles": ["main.jai"]}
    if (auto* opts = p.getObject("initializationOptions")) {
      if (auto t = opts->getString("target")) {
        if (const TargetDesc* td = target_by_arch(t->str())) target_ = td;
        else notify("window/showMessage", json::Object{{"type", 1}, {"message", "ojay-lsp: unknown target '" + t->str() +
                                                                                     "' (x86_64, arm32, riscv32)"}});
      }
      if (auto* a = opts->getArray("args")) {
        args_.clear();
        for (auto& x : *a) args_.push_back(x.getAsString().value_or("").str());
      }
      if (auto* m = opts->getArray("mainFiles")) {
        mains_.clear();
        for (auto& x : *m) {
          std::string f = x.getAsString().value_or("").str();
          if (!llvm::sys::path::is_absolute(f) && !root.empty()) f = root + "/" + f;
          mains_.push_back(absolute(f));
        }
      }
    }
    json::Object caps{
        {"textDocumentSync", json::Object{{"openClose", true}, {"change", 1}, {"save", true}}},
        {"hoverProvider", true},
        {"definitionProvider", true},
        {"documentSymbolProvider", true},
        {"completionProvider", json::Object{{"triggerCharacters", json::Array{".", "#"}}}},
        {"signatureHelpProvider", json::Object{{"triggerCharacters", json::Array{"(", ","}},
                                               {"retriggerCharacters", json::Array{")"}}}},
        {"referencesProvider", true},
        {"renameProvider", json::Object{{"prepareProvider", true}}},
        {"inlayHintProvider", true},
        {"semanticTokensProvider", json::Object{{"legend", json::Object{{"tokenTypes", token_types()},
                                                                         {"tokenModifiers", token_modifiers()}}},
                                                 {"full", true}}},
        {"experimental", json::Object{{"ojayExpansion", true}}},  // the ojay/expansion request
    };
    if (utf8_) caps["positionEncoding"] = "utf-8";
    reply(id, json::Object{{"capabilities", std::move(caps)},
                           {"serverInfo", json::Object{{"name", "ojay-lsp"}, {"version", OJAY_VERSION}}}});
    if (!mains_.empty()) schedule();
  }

  // ---------------------------------------------------------------- positions

  std::string text_of(const std::string& path) {
    auto it = docs_.find(path);
    if (it != docs_.end()) return it->second.text;
    std::string t;
    read_whole_file(path, t);
    return t;
  }

  static std::string line_of(const std::string& text, uint32_t line) {  // 0-based line
    size_t pos = 0;
    for (uint32_t i = 0; i < line; ++i) {
      pos = text.find('\n', pos);
      if (pos == std::string::npos) return "";
      ++pos;
    }
    size_t end = text.find('\n', pos);
    std::string l = text.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
    if (!l.empty() && l.back() == '\r') l.pop_back();
    return l;
  }

  // A byte offset in a line as the client counts (UTF-16 code units unless UTF-8 was agreed).
  uint32_t to_client(const std::string& line, uint32_t bytes) const {
    if (utf8_) return bytes;
    uint32_t units = 0;
    for (size_t i = 0; i < line.size() && i < bytes;) {
      unsigned char c = (unsigned char)line[i];
      size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
      units += n == 4 ? 2 : 1;
      i += n;
    }
    return units;
  }
  uint32_t from_client(const std::string& line, uint32_t units) const {
    if (utf8_) return units;
    uint32_t u = 0;
    size_t i = 0;
    while (i < line.size() && u < units) {
      unsigned char c = (unsigned char)line[i];
      size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
      u += n == 4 ? 2 : 1;
      i += n;
    }
    return (uint32_t)i;
  }

  // The LSP range of `l` (its length, or the word / character at it).
  json::Value range(const EditorLocation& l, std::map<std::string, std::string>* texts = nullptr) {
    if (l.line == 0) return json::Object{{"start", json::Object{{"line", 0}, {"character", 0}}},
                                         {"end", json::Object{{"line", 0}, {"character", 0}}}};
    std::string text;
    if (texts) {
      auto it = texts->find(l.file);
      if (it == texts->end()) it = texts->emplace(l.file, text_of(l.file)).first;
      text = it->second;
    } else {
      text = text_of(l.file);
    }
    std::string line = line_of(text, l.line - 1);
    uint32_t start = l.col ? l.col - 1 : 0;
    uint32_t end = start + l.len;
    if (l.len == 0) {  // a diagnostic: the word there, else one character
      end = start;
      auto word = [&](size_t i) { return i < line.size() && (isalnum((unsigned char)line[i]) || line[i] == '_'); };
      while (word(end)) ++end;
      if (end == start && start < line.size()) ++end;
    }
    return json::Object{{"start", json::Object{{"line", l.line - 1}, {"character", to_client(line, start)}}},
                        {"end", json::Object{{"line", l.line - 1}, {"character", to_client(line, end)}}}};
  }

  std::string uri_for(const std::string& path) {
    auto it = docs_.find(path);
    return it != docs_.end() && !it->second.uri.empty() ? it->second.uri : path_to_uri(path);
  }

  // ---------------------------------------------------------------- what is checked

  // The analysis that covers `path`: a program that loads it, else its own.
  const Checked* checked_for(const std::string& path) {
    const Checked* own = nullptr;
    for (auto& [root, c] : analyses_) {
      bool has = false;
      for (auto& f : c.a.files) has |= f == path;
      if (!has) continue;
      if (root != path) return &c;
      own = &c;
    }
    return own;
  }
  const EditorAnalysis* analysis_for(const std::string& path) {
    const Checked* c = checked_for(path);
    return c ? &c->a : nullptr;
  }

  void schedule() {
    check_due_ = Clock::now() + std::chrono::milliseconds(150);
    if (child_pid_ > 0) {  // out of date: start over
      kill(child_pid_, SIGKILL);
      waitpid(child_pid_, nullptr, 0);
      close(child_fd_);
      child_pid_ = -1;
      child_fd_ = -1;
      queue_.clear();
    }
  }

  // The programs to check: the configured main files, else each open file
  // that no other checked program loads.
  void plan_checks() {
    std::set<std::string> roots(mains_.begin(), mains_.end());
    if (mains_.empty()) {
      for (auto& [path, doc] : docs_) {
        bool covered = false;
        for (auto& [root, c] : analyses_) {
          if (root == path || !docs_.count(root)) continue;
          for (auto& f : c.a.files) covered |= f == path;
        }
        if (!covered) roots.insert(path);
      }
    }
    for (auto it = analyses_.begin(); it != analyses_.end();)
      it = roots.count(it->first) ? std::next(it) : analyses_.erase(it);
    queue_.assign(roots.begin(), roots.end());
  }

  void start_next_check() {
    if (queue_.empty() || child_pid_ > 0) return;
    std::string root = queue_.front();
    queue_.erase(queue_.begin());
    std::map<std::string, std::string> overlays;
    child_versions_.clear();
    for (auto& [path, doc] : docs_) {
      overlays[path] = doc.text;
      child_versions_[path] = doc.version;
    }
    std::vector<std::string> args = args_;
    args.push_back(root);
    int fds[2];
    if (pipe(fds) != 0) return;
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
      close(fds[0]);
      close(fds[1]);
      return;
    }
    if (pid == 0) {  // the child: check, send the analysis, exit
      close(fds[0]);
      close(0);
      int null_fd = open("/dev/null", O_RDWR);
      dup2(null_fd, 1);  // what #run code prints must not reach the protocol stream
      EditorAnalysis a = analyze_for_editor(args, *target_, overlays);
      std::string s = analysis_to_json(a);
      size_t off = 0;
      while (off < s.size()) {
        ssize_t n = write(fds[1], s.data() + off, s.size() - off);
        if (n <= 0) break;
        off += (size_t)n;
      }
      _exit(0);
    }
    close(fds[1]);
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    child_pid_ = pid;
    child_fd_ = fds[0];
    child_root_ = root;
    child_out_.clear();
  }

  void read_child() {
    char buf[65536];
    for (;;) {
      ssize_t n = read(child_fd_, buf, sizeof buf);
      if (n > 0) {
        child_out_.append(buf, (size_t)n);
        continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
      break;  // the end: the child is done
    }
    close(child_fd_);
    child_fd_ = -1;
    int status = 0;
    waitpid(child_pid_, &status, 0);
    child_pid_ = -1;
    std::optional<EditorAnalysis> a;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) a = analysis_from_json(child_out_);
    if (!a) {  // the checker crashed (a compiler bug) or exited on bad options
      EditorAnalysis failed;
      failed.files.push_back(child_root_);
      std::string why = WIFSIGNALED(status) ? "signal " + std::to_string(WTERMSIG(status))
                                            : "exit status " + std::to_string(WEXITSTATUS(status));
      failed.diagnostics.push_back({{child_root_, 1, 1, 0}, true,
                                    "ojay-lsp: the check of this program stopped unexpectedly (" + why +
                                        "); compile it with the compiler to see why"});
      a = std::move(failed);
    }
    analyses_[child_root_] = {std::move(*a), child_versions_};
    if (!queue_.empty()) return start_next_check();
    // The round is done. A file that another program loads is no longer
    // checked on its own; a program that is newly its own is checked now.
    std::set<std::string> before;
    for (auto& [root, c] : analyses_) before.insert(root);
    plan_checks();
    std::vector<std::string> fresh;
    for (auto& r : queue_)
      if (!before.count(r)) fresh.push_back(r);
    queue_ = std::move(fresh);
    if (!queue_.empty()) return start_next_check();
    publish();
  }

  // Diagnostics for every file of the checked programs (and empty ones where
  // there were some before).
  void publish() {
    std::map<std::string, json::Array> by_file;
    std::map<std::string, std::string> texts;
    std::set<std::string> files;
    std::map<std::string, int64_t> versions;
    for (auto& [root, c] : analyses_)
      for (auto& f : c.a.files) files.insert(f);
    for (auto& f : files) {
      const Checked* c = checked_for(f);
      if (!c) continue;
      const EditorAnalysis* a = &c->a;
      if (auto v = c->versions.find(f); v != c->versions.end()) versions[f] = v->second;
      auto& list = by_file[f];
      for (auto& d : a->diagnostics) {
        std::string file = d.at.file.empty() ? (a->files.empty() ? f : a->files[0]) : d.at.file;
        if (file != f) continue;
        EditorLocation at = d.at;
        at.file = file;
        list.push_back(json::Object{{"range", range(at, &texts)}, {"severity", d.error ? 1 : 2},
                                    {"source", "ojay"}, {"message", d.message}});
      }
    }
    std::set<std::string> now;
    for (auto& [f, list] : by_file) {
      if (list.empty() && !published_.count(f) && !docs_.count(f)) continue;  // (open files: always)
      if (!list.empty()) now.insert(f);
      json::Object params{{"uri", uri_for(f)}, {"diagnostics", std::move(list)}};
      if (auto v = versions.find(f); v != versions.end()) params["version"] = v->second;  // the text checked
      notify("textDocument/publishDiagnostics", std::move(params));
    }
    for (auto& f : published_)
      if (!now.count(f) && !by_file.count(f))
        notify("textDocument/publishDiagnostics", json::Object{{"uri", uri_for(f)}, {"diagnostics", json::Array{}}});
    published_ = std::move(now);
  }

  // ---------------------------------------------------------------- hover, definition, symbols

  // The resolved name at the request's position, if any.
  const EditorRef* ref_at(const json::Object& p, std::string* path_out) {
    auto* td = p.getObject("textDocument");
    auto* pos = p.getObject("position");
    if (!td || !pos) return nullptr;
    std::string path = uri_to_path(td->getString("uri").value_or("").str());
    if (path_out) *path_out = path;
    const EditorAnalysis* a = analysis_for(path);
    if (!a) return nullptr;
    uint32_t line = (uint32_t)pos->getInteger("line").value_or(0) + 1;
    std::string text = line_of(text_of(path), line - 1);
    uint32_t col = from_client(text, (uint32_t)pos->getInteger("character").value_or(0)) + 1;
    const EditorRef* best = nullptr;
    for (auto& r : a->refs)
      if (r.at.file == path && r.at.line == line && r.at.col <= col && col <= r.at.col + r.at.len)
        if (!best || r.at.len < best->at.len) best = &r;
    return best;
  }

  void hover(const json::Value& id, const json::Object& p) {
    const EditorRef* r = ref_at(p, nullptr);
    const EditorExpansion* x = expansion_at(p);
    if ((!r || r->hover.empty()) && !x) return reply(id, nullptr);
    std::string md;
    if (r && !r->hover.empty()) md = "```jai\n" + r->hover + "\n```";
    if (x) {  // what the code here expands to
      std::string text = x->text.size() > 4000 ? x->text.substr(0, 4000) + "\n..." : x->text;
      md += (md.empty() ? "" : "\n\n---\n\n") + x->title + ":\n\n```jai\n" + text + "\n```";
    }
    json::Object result{{"contents", json::Object{{"kind", "markdown"}, {"value", md}}}};
    if (r) result["range"] = range(r->at);
    reply(id, std::move(result));
  }

  // The expansion of the code at the request's position (an #insert, a macro's call).
  const EditorExpansion* expansion_at(const json::Object& p) {
    auto* td = p.getObject("textDocument");
    auto* pos = p.getObject("position");
    if (!td || !pos) return nullptr;
    std::string path = uri_to_path(td->getString("uri").value_or("").str());
    const EditorAnalysis* a = analysis_for(path);
    if (!a) return nullptr;
    uint32_t line = (uint32_t)pos->getInteger("line").value_or(0) + 1;
    uint32_t col = from_client(line_of(text_of(path), line - 1), (uint32_t)pos->getInteger("character").value_or(0)) + 1;
    for (auto& x : a->expansions)
      if (x.at.file == path && x.at.line == line && x.at.col <= col && col <= x.at.col + std::max<uint32_t>(x.at.len, 1))
        return &x;
    return nullptr;
  }

  // ojay/expansion {textDocument, position} -> {title, text} or null: for an
  // editor command that shows it as a document of its own.
  void expansion_request(const json::Value& id, const json::Object& p) {
    const EditorExpansion* x = expansion_at(p);
    if (!x) return reply(id, nullptr);
    reply(id, json::Object{{"title", x->title}, {"text", x->text}});
  }

  static json::Array token_types() {
    json::Array a;
    for (const char* t : kEditorTokenTypes) a.push_back(t);
    return a;
  }
  static json::Array token_modifiers() {
    json::Array a;
    for (const char* m : kEditorTokenModifiers) a.push_back(m);
    return a;
  }

  void semantic_tokens(const json::Value& id, const json::Object& p) {
    auto* td = p.getObject("textDocument");
    std::string path = td ? uri_to_path(td->getString("uri").value_or("").str()) : "";
    const EditorAnalysis* a = analysis_for(path);
    json::Array data;
    if (a) {
      std::vector<const EditorRef*> mine;
      for (auto& r : a->refs)
        if (r.at.file == path && r.token >= 0 && r.at.len > 0) mine.push_back(&r);
      std::sort(mine.begin(), mine.end(), [](auto* x, auto* y) {
        return std::tie(x->at.line, x->at.col) < std::tie(y->at.line, y->at.col);
      });
      std::string text = text_of(path);
      uint32_t prev_line = 0, prev_char = 0, last_line = 0, last_end = 0, cached = 0;
      std::string line;
      for (auto* r : mine) {
        if (r->at.line != cached) {
          line = line_of(text, r->at.line - 1);
          cached = r->at.line;
        }
        if (r->at.col - 1 + r->at.len > line.size()) continue;  // (an older text's position)
        uint32_t start = to_client(line, r->at.col - 1), end = to_client(line, r->at.col - 1 + r->at.len);
        uint32_t l = r->at.line - 1;
        if (l == last_line && start < last_end && !data.empty()) continue;  // (overlapping)
        data.push_back(l - prev_line);
        data.push_back(l == prev_line ? start - prev_char : start);
        data.push_back(end - start);
        data.push_back(r->token);
        data.push_back(r->mods);
        prev_line = l;
        prev_char = start;
        last_line = l;
        last_end = end;
      }
    }
    reply(id, json::Object{{"data", std::move(data)}});
  }

  void inlay_hints(const json::Value& id, const json::Object& p) {
    auto* td = p.getObject("textDocument");
    std::string path = td ? uri_to_path(td->getString("uri").value_or("").str()) : "";
    const EditorAnalysis* a = analysis_for(path);
    uint32_t from = 0, to = UINT32_MAX;
    if (auto* rg = p.getObject("range")) {
      if (auto* s = rg->getObject("start")) from = (uint32_t)s->getInteger("line").value_or(0);
      if (auto* e = rg->getObject("end")) to = (uint32_t)e->getInteger("line").value_or(UINT32_MAX);
    }
    json::Array out;
    if (a) {
      std::string text = text_of(path);
      for (auto& h : a->hints) {
        if (h.at.file != path || h.at.line == 0 || h.at.line - 1 < from || h.at.line - 1 > to) continue;
        std::string line = line_of(text, h.at.line - 1);
        if (h.at.col - 1 > line.size()) continue;
        json::Object o{{"position", json::Object{{"line", h.at.line - 1}, {"character", to_client(line, h.at.col - 1)}}},
                       {"label", h.label}, {"paddingLeft", h.pad_left}, {"paddingRight", h.pad_right}};
        if (h.kind) o["kind"] = h.kind;
        out.push_back(std::move(o));
      }
    }
    reply(id, std::move(out));
  }

  void definition(const json::Value& id, const json::Object& p) {
    const EditorRef* r = ref_at(p, nullptr);
    if (!r || r->def.file.empty()) return reply(id, nullptr);
    reply(id, json::Object{{"uri", uri_for(r->def.file)}, {"range", range(r->def)}});
  }

  json::Value symbol_value(const EditorSymbol& s) {
    json::Array children;
    for (auto& c : s.children) children.push_back(symbol_value(c));
    json::Value rg = range(s.at);
    return json::Object{{"name", s.name}, {"detail", s.detail}, {"kind", s.kind},
                        {"range", rg}, {"selectionRange", rg}, {"children", std::move(children)}};
  }

  // ---------------------------------------------------------------- completion, signature help

  struct Cursor {
    std::string path, text, line;  // the document, its text, the cursor's line
    uint32_t line_no = 0;          // 1-based
    uint32_t col = 0;              // 0-based byte column
    size_t offset = 0;             // in text
  };
  std::optional<Cursor> cursor(const json::Object& p) {
    auto* td = p.getObject("textDocument");
    auto* pos = p.getObject("position");
    if (!td || !pos) return std::nullopt;
    Cursor c;
    c.path = uri_to_path(td->getString("uri").value_or("").str());
    c.text = text_of(c.path);
    c.line_no = (uint32_t)pos->getInteger("line").value_or(0) + 1;
    c.line = line_of(c.text, c.line_no - 1);
    c.col = std::min<uint32_t>(from_client(c.line, (uint32_t)pos->getInteger("character").value_or(0)),
                               (uint32_t)c.line.size());
    size_t off = 0;
    for (uint32_t i = 1; i < c.line_no; ++i) {
      size_t nl = c.text.find('\n', off);
      if (nl == std::string::npos) break;
      off = nl + 1;
    }
    c.offset = off + c.col;
    return c;
  }

  static bool before(const EditorLocation& at, uint32_t line, uint32_t col) {  // (col: 1-based)
    return at.line < line || (at.line == line && at.col <= col);
  }

  // The names visible at the cursor: the innermost procedure's, declared
  // before it (most recent first), then those of the file's unit.
  std::vector<const EditorName*> visible(const EditorAnalysis& a, const Cursor& c) {
    std::vector<const EditorName*> out;
    const EditorScope* inner = nullptr;
    for (auto& pr : a.procs) {
      if (pr.start.file != c.path) continue;
      if (!before(pr.start, c.line_no, c.col + 1) || before(pr.end, c.line_no, c.col)) continue;
      if (!inner || before(inner->start, pr.start.line, pr.start.col)) inner = &pr;
    }
    if (inner) {
      std::vector<const EditorName*> locals;
      for (auto& n : inner->names)
        if (n.at.file == c.path && before(n.at, c.line_no, c.col)) locals.push_back(&n);
      std::sort(locals.begin(), locals.end(),  // the latest declaration first (it hides earlier ones)
                [](auto* x, auto* y) { return std::tie(y->at.line, y->at.col) < std::tie(x->at.line, x->at.col); });
      out = locals;
    }
    auto u = a.file_unit.find(c.path);
    if (u != a.file_unit.end() && (size_t)u->second < a.units.size())
      for (auto& n : a.units[(size_t)u->second]) out.push_back(&n);
    return out;
  }

  // The chain of names before position `end` in `line` (`a.b[i].c`), as parts
  // ("[]" for an index); false if it is not such a chain.
  static bool chain_before(const std::string& line, size_t end, std::vector<std::string>& parts) {
    size_t i = end;
    for (;;) {
      while (i > 0 && line[i - 1] == ']') {  // an index: skip it
        int depth = 0;
        size_t j = i;
        while (j > 0) {
          char ch = line[--j];
          if (ch == ']') ++depth;
          else if (ch == '[' && --depth == 0) break;
        }
        if (depth != 0) return false;
        parts.insert(parts.begin(), "[]");
        i = j;
      }
      size_t s = i;
      while (s > 0 && ident_char(line[s - 1])) --s;
      if (s == i || isdigit((unsigned char)line[s])) return false;
      parts.insert(parts.begin(), line.substr(s, i - s));
      if (s > 0 && line[s - 1] == '.' && !(s > 1 && line[s - 2] == '.')) {
        i = s - 1;
        continue;
      }
      return true;
    }
  }

  // What a chain of names is: the entries for its last part (overloads: several).
  std::vector<const EditorName*> resolve_chain(const EditorAnalysis& a, const Cursor& c,
                                               const std::vector<std::string>& parts) {
    std::vector<const EditorName*> cur;
    if (parts.empty() || parts[0] == "[]") return cur;
    for (auto* n : visible(a, c))
      if (n->name == parts[0]) cur.push_back(n);
    for (size_t i = 1; i < parts.size() && !cur.empty(); ++i) {
      int t = cur[0]->type;
      std::vector<const EditorName*> next;
      if (t < 0 || (size_t)t >= a.types.size()) return {};
      if (parts[i] == "[]") {
        int el = a.types[(size_t)t].elem;
        if (el < 0) return {};
        static thread_local EditorName element;
        element = EditorName{};
        element.type = el;
        next.push_back(&element);
      } else {
        for (auto& m : a.types[(size_t)t].members)
          if (m.name == parts[i]) next.push_back(&m);
      }
      cur = std::move(next);
    }
    return cur;
  }

  static const std::vector<std::string>& keywords() {
    static const std::vector<std::string> k = {
        "if", "else", "then", "ifx", "case", "for", "while", "break", "continue", "return", "defer", "remove",
        "struct", "union", "enum", "enum_flags", "using", "cast", "xx", "inline", "push_context", "true", "false",
        "null", "it", "it_index", "context", "operator"};
    return k;
  }
  static const std::vector<std::string>& directives() {
    static const std::vector<std::string> d = {
        "import", "load", "run", "if", "ifx", "assert", "insert", "code", "expand", "modify", "complete", "through",
        "char", "string", "file", "filepath", "line", "location", "caller_location", "caller_code", "compile_time",
        "procedure_name", "procedure_of_call", "exists", "this", "type", "bake_arguments", "bake_constants",
        "foreign", "c_call", "system_library", "library", "program_export", "elsewhere", "no_context", "compiler",
        "scope_file", "scope_export", "scope_module", "align", "place", "as", "add_context", "Context", "no_padding", "no_reset",
        "entry_point", "no_call", "must", "deprecated", "no_abc", "symmetric", "asm", "module_parameters"};
    return d;
  }

  json::Value item(const EditorName& n) {
    json::Object o{{"label", n.name}, {"kind", n.kind ? n.kind : 6}};
    if (!n.detail.empty()) o["detail"] = n.detail;
    return o;
  }

  void completion(const json::Value& id, const json::Object& p) {
    auto c = cursor(p);
    const EditorAnalysis* a = c ? analysis_for(c->path) : nullptr;
    json::Array items;
    if (!c) return reply(id, std::move(items));
    size_t start = c->col;
    while (start > 0 && ident_char(c->line[start - 1])) --start;
    std::set<std::string> seen;
    auto add = [&](const EditorName& n) {
      if (seen.insert(n.name).second) items.push_back(item(n));
    };
    if (start > 0 && c->line[start - 1] == '#') {  // a directive
      for (auto& d : directives()) items.push_back(json::Object{{"label", d}, {"kind", 14}});
    } else if (start > 0 && c->line[start - 1] == '.') {  // a member: what the chain before the '.' is
      std::vector<std::string> parts;
      if (a && start >= 2 && c->line[start - 2] != '.' && chain_before(c->line, start - 1, parts)) {
        auto found = resolve_chain(*a, *c, parts);
        if (!found.empty() && found[0]->type >= 0 && (size_t)found[0]->type < a->types.size())
          for (auto& m : a->types[(size_t)found[0]->type].members) add(m);
      }
    } else {
      if (a)
        for (auto* n : visible(*a, *c)) add(*n);
      for (auto& k : keywords())
        if (seen.insert(k).second) items.push_back(json::Object{{"label", k}, {"kind", 14}});
    }
    reply(id, json::Object{{"isIncomplete", false}, {"items", std::move(items)}});
  }

  void signature_help(const json::Value& id, const json::Object& p) {
    auto c = cursor(p);
    const EditorAnalysis* a = c ? analysis_for(c->path) : nullptr;
    if (!c || !a) return reply(id, nullptr);
    // The call the cursor is in: the '(' before it that is not closed yet.
    int depth = 0, commas = 0;
    size_t i = c->offset, open = std::string::npos;
    size_t limit = i > 4000 ? i - 4000 : 0;
    char quote = 0;
    while (i > limit) {
      char ch = c->text[--i];
      if (quote) {
        if (ch == quote) quote = 0;
        continue;
      }
      if (ch == '"') quote = ch;
      else if (ch == ')' || ch == ']' || ch == '}') ++depth;
      else if (ch == '(' || ch == '[' || ch == '{') {
        if (depth == 0) {
          if (ch == '(') open = i;
          break;
        }
        --depth;
      } else if (ch == ',' && depth == 0) {
        ++commas;
      } else if (ch == ';' && depth == 0) {
        break;
      }
    }
    if (open == std::string::npos) return reply(id, nullptr);
    size_t line_start = c->text.rfind('\n', open);
    line_start = line_start == std::string::npos ? 0 : line_start + 1;
    std::string line = c->text.substr(line_start, open - line_start);
    std::vector<std::string> parts;
    if (!chain_before(line, line.size(), parts)) return reply(id, nullptr);
    json::Array sigs;
    for (auto* n : resolve_chain(*a, *c, parts)) {
      if (!n->is_proc) continue;
      json::Array params;
      size_t from = 0;
      for (auto& prm : n->params) {
        std::string want = prm.substr(0, prm.find(" = ..."));
        size_t at = n->detail.find(want, from);
        if (at == std::string::npos) {
          params.push_back(json::Object{{"label", prm}});
        } else {
          params.push_back(json::Object{{"label", json::Array{to_client(n->detail, (uint32_t)at),
                                                              to_client(n->detail, (uint32_t)(at + want.size()))}}});
          from = at + want.size();
        }
      }
      sigs.push_back(json::Object{{"label", n->detail}, {"parameters", std::move(params)}});
    }
    if (sigs.empty()) return reply(id, nullptr);
    reply(id, json::Object{{"signatures", std::move(sigs)}, {"activeSignature", 0}, {"activeParameter", commas}});
  }

  // ---------------------------------------------------------------- references, rename

  // Every place that names what the ref at the position names (its declaration too), in every checked program.
  std::vector<EditorLocation> occurrences(const EditorRef& r, bool with_declaration) {
    std::vector<EditorLocation> out;
    std::set<std::tuple<std::string, uint32_t, uint32_t>> seen;
    for (auto& [root, ch] : analyses_)
      for (auto& x : ch.a.refs) {
        if (x.def.file != r.def.file || x.def.line != r.def.line || x.def.col != r.def.col) continue;
        bool is_decl = x.at.file == x.def.file && x.at.line == x.def.line && x.at.col == x.def.col;
        if (is_decl && !with_declaration) continue;
        if (seen.insert({x.at.file, x.at.line, x.at.col}).second) out.push_back(x.at);
      }
    std::sort(out.begin(), out.end(), [](auto& x, auto& y) {
      return std::tie(x.file, x.line, x.col) < std::tie(y.file, y.line, y.col);
    });
    return out;
  }

  void references(const json::Value& id, const json::Object& p) {
    const EditorRef* r = ref_at(p, nullptr);
    if (!r || r->def.file.empty()) return reply(id, json::Array{});
    bool decl = true;
    if (auto* ctx = p.getObject("context")) decl = ctx->getBoolean("includeDeclaration").value_or(true);
    json::Array out;
    std::map<std::string, std::string> texts;
    for (auto& l : occurrences(*r, decl)) out.push_back(json::Object{{"uri", uri_for(l.file)}, {"range", range(l, &texts)}});
    reply(id, std::move(out));
  }

  // Why a rename cannot be done now ("" if it can).
  std::string rename_problem(const EditorRef* r) {
    if (!r) return "there is no name here that ojay-lsp knows";
    if (r->def.file.empty()) return "this name is built into the compiler";
    if (check_due_ || child_pid_ > 0) return "the program is being checked again; try once it is done";
    for (auto& [root, ch] : analyses_)  // (positions of an older text would be wrong)
      for (auto& [path, version] : ch.versions) {
        auto d = docs_.find(path);
        if (d != docs_.end() && d->second.version != version) return "the program is being checked again; try once it is done";
      }
    return "";
  }

  void prepare_rename(const json::Value& id, const json::Object& p) {
    const EditorRef* r = ref_at(p, nullptr);
    std::string why = rename_problem(r);
    if (!why.empty()) return reply_error(id, -32803, "cannot rename: " + why);
    std::string name = line_of(text_of(r->at.file), r->at.line - 1).substr(r->at.col - 1, r->at.len);
    reply(id, json::Object{{"range", range(r->at)}, {"placeholder", name}});
  }

  void rename(const json::Value& id, const json::Object& p) {
    const EditorRef* r = ref_at(p, nullptr);
    std::string why = rename_problem(r);
    if (!why.empty()) return reply_error(id, -32803, "cannot rename: " + why);
    std::string to = p.getString("newName").value_or("").str();
    bool ok = !to.empty() && !isdigit((unsigned char)to[0]);
    for (char ch : to) ok &= ident_char(ch);
    for (auto& k : keywords()) ok &= k != to || k == "it" || k == "it_index" || k == "context";
    if (!ok) return reply_error(id, -32602, "cannot rename: '" + to + "' is not a name");
    std::map<std::string, json::Array> edits;
    std::map<std::string, std::string> texts;
    for (auto& l : occurrences(*r, true))
      edits[uri_for(l.file)].push_back(json::Object{{"range", range(l, &texts)}, {"newText", to}});
    json::Object changes;
    for (auto& [uri, list] : edits) changes[uri] = std::move(list);
    reply(id, json::Object{{"changes", std::move(changes)}});
  }

  void document_symbols(const json::Value& id, const json::Object& p) {
    auto* td = p.getObject("textDocument");
    if (!td) return reply(id, json::Array{});
    std::string path = uri_to_path(td->getString("uri").value_or("").str());
    const EditorAnalysis* a = analysis_for(path);
    json::Array out;
    if (a) {
      std::vector<const EditorSymbol*> mine;
      for (auto& s : a->symbols)
        if (s.at.file == path) mine.push_back(&s);
      std::sort(mine.begin(), mine.end(), [](auto* x, auto* y) {
        return x->at.line != y->at.line ? x->at.line < y->at.line : x->at.col < y->at.col;
      });
      for (auto* s : mine) out.push_back(symbol_value(*s));
    }
    reply(id, std::move(out));
  }
};

void usage(std::ostream& os) {
  os << "usage: ojay-lsp [--target x86_64|arm32|riscv32] [--main <file.jai>]... [-- <compiler options>]\n"
     << "\n"
     << "A language server for Jai (the Language Server Protocol over standard input and output),\n"
     << "on the ojay compilers' front end: diagnostics, hover, go to definition, outline, completion,\n"
     << "signature help, references, rename, semantic tokens, inlay hints, expansions (ojay/expansion).\n"
     << "\n"
     << "  --target <arch>   the compiler whose target to check for (default x86_64); its #if CPU / OS\n"
     << "  --main <file>     a main program to check (repeatable); without one, each open file that\n"
     << "                    no other checked program loads is checked as a program\n"
     << "  -- <options>      compiler options for the checks (-I <dir>, --os, --target, --cpu, ...)\n"
     << "  --dump-analysis <file.jai> [<compiler options>]   check one program and print what the\n"
     << "                    server knows about it as JSON (for debugging)\n"
     << "\n"
     << "Editors may give the same as initializationOptions:\n"
     << "  {\"target\": \"arm32\", \"mainFiles\": [\"main.jai\"], \"args\": [\"-I\", \"modules\"]}\n";
}

}  // namespace
}  // namespace ojay

int main(int argc, char** argv) {
  const ojay::TargetDesc* target = ojay::target_by_arch("x86_64");
  std::vector<std::string> args, mains;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "-h" || a == "--help") {
      ojay::usage(std::cout);
      return 0;
    } else if (a == "--version") {
      std::cout << "ojay-lsp " << OJAY_VERSION << "\n";
      return 0;
    } else if (a == "--dump-analysis" && i + 1 < argc) {  // (debugging: one check, its analysis as JSON)
      std::vector<std::string> cargs(argv + i + 2, argv + argc);
      cargs.push_back(argv[i + 1]);
      std::cout << ojay::analysis_to_json(ojay::analyze_for_editor(cargs, *target, {})) << "\n";
      return 0;
    } else if (a == "--stdio") {
      // (the transport; the only one)
    } else if ((a == "--target" || a == "--main") && i + 1 < argc) {
      std::string v = argv[++i];
      if (a == "--main") {
        mains.push_back(v);
      } else if (!(target = ojay::target_by_arch(v))) {
        std::cerr << "ojay-lsp: unknown target '" << v << "' (x86_64, arm32, riscv32)\n";
        return 2;
      }
    } else if (a == "--") {
      args.assign(argv + i + 1, argv + argc);
      break;
    } else {
      std::cerr << "ojay-lsp: unknown option '" << a << "' (see --help)\n";
      return 2;
    }
  }
  return ojay::Server(target, std::move(args), std::move(mains)).run();
}
