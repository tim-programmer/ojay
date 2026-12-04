// Shared infrastructure: source files, locations, diagnostics.
#pragma once

#include <cstdint>
#include <deque>
#include <sstream>
#include <stdexcept>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace ojay {

struct SourceLoc {
  uint32_t file = 0;
  uint32_t line = 0;  // 1-based; 0 means "no location"
  uint32_t col = 0;   // 1-based
};

struct SourceFile {
  std::string path;
  std::string text;
  SourceLoc origin;  // text made by #insert: where it was inserted (line 0 otherwise)
  mutable std::vector<size_t> line_starts;  // byte offset of each 1-based line, built lazily
};

class SourceManager {
 public:
  uint32_t add(std::string path, std::string text, SourceLoc origin = {}) {
    files_.push_back({std::move(path), std::move(text), origin, {}});
    return static_cast<uint32_t>(files_.size() - 1);
  }
  const SourceFile& get(uint32_t id) const { return files_.at(id); }
  size_t count() const { return files_.size(); }

  std::string describe(SourceLoc loc) const {
    if (loc.line == 0 || loc.file >= files_.size()) return "<unknown>";
    std::ostringstream os;
    os << files_[loc.file].path << ":" << loc.line << ":" << loc.col;
    return os.str();
  }

  // Returns the text of the line containing `loc` (without newline).
  std::string line_text(SourceLoc loc) const {
    if (loc.line == 0 || loc.file >= files_.size()) return {};
    const SourceFile& f = files_[loc.file];
    const std::string& t = f.text;
    if (f.line_starts.empty()) {
      f.line_starts.push_back(0);
      for (size_t i = 0; i < t.size(); ++i)
        if (t[i] == '\n') f.line_starts.push_back(i + 1);
    }
    size_t idx = (size_t)loc.line - 1;
    if (idx >= f.line_starts.size()) return {};
    size_t pos = f.line_starts[idx];
    size_t end = idx + 1 < f.line_starts.size() ? f.line_starts[idx + 1] - 1 : t.size();
    return t.substr(pos, end >= pos ? end - pos : 0);
  }

 private:
  std::deque<SourceFile> files_;
};

struct CompileError : std::runtime_error {
  SourceLoc loc;
  CompileError(SourceLoc l, const std::string& msg) : std::runtime_error(msg), loc(l) {}
};

template <typename... Args>
std::string cat(Args&&... args) {
  std::ostringstream os;
  (os << ... << args);
  return os.str();
}

template <typename... Args>
[[noreturn]] void fail(SourceLoc loc, Args&&... args) {
  throw CompileError(loc, cat(std::forward<Args>(args)...));
}

// Error recovery: while an ErrorSink is installed (error_sink()), the parser
// and the checker report an error here and go on with the next statement or
// declaration, instead of stopping at the first. The same error (place and
// text) is kept once.
struct ErrorSink {
  std::vector<CompileError> errors;
  size_t parse_errors = 0;  // how many of them the parser reported
  std::set<std::pair<std::tuple<uint32_t, uint32_t, uint32_t>, std::string>> seen;
  static constexpr size_t kLimit = 100;  // after so many, the next one stops the compilation
  void report(const CompileError& e, bool from_parser = false) {
    // (The first line: an error in a macro or a polymorphic procedure is one, wherever it is expanded.)
    std::string first = e.what();
    first = first.substr(0, first.find('\n'));
    if (!seen.insert({{e.loc.file, e.loc.line, e.loc.col}, first}).second) return;
    if (errors.size() >= kLimit) throw CompileError(SourceLoc{}, "too many errors; stopping");
    errors.push_back(e);
    if (from_parser) ++parse_errors;
  }
};
inline ErrorSink*& error_sink() {
  static ErrorSink* sink = nullptr;
  return sink;
}
// Installs `s` (null: no recovery) for a scope.
struct ErrorSinkScope {
  ErrorSink* prev;
  explicit ErrorSinkScope(ErrorSink* s) : prev(error_sink()) { error_sink() = s; }
  ~ErrorSinkScope() { error_sink() = prev; }
};
// Inside a try whose catch must see the errors (anywhere: every checker
// shares it), there is no recovery.
inline int& no_recover_depth() {
  static int depth = 0;
  return depth;
}

// Thrown when code uses a declaration that failed to check (its error is
// already reported): the statement using it is dropped without an error of
// its own. Only the recovery points catch it.
struct Poisoned {};

}  // namespace ojay
