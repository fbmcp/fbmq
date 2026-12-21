// Author: Ioannis Brant-Ioannidis

// Context, Session and the read loop.
//
// A read sends one statement, then turns each row into a record as it
// arrives: its values are copied into the batch's buffer once (as the raw
// JSON text, with the attribute values pointing into it where no escaping
// was needed), the time is read, and the filter decides at once whether
// the record stays. A batch holds up to 4096 records.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "fbmq/fbmq.h"
#include "src/core/time.h"
#include "src/drivers/driver.h"
#include "src/engine/filter_compile.h"
#include "src/engine/sql.h"
#include "src/license/license.h"

namespace fbmq {

using internal::CompiledFilter;
using internal::Connection;
using internal::Rows;
using internal::ValueType;

// ---------------------------------------------------------------------------
// Version, drivers, license
// ---------------------------------------------------------------------------

std::string_view Version() { return "4.0.0"; }

std::vector<std::string> Drivers() {
  std::vector<std::string> d;
#if defined(FBMQ_WITH_DUCKDB)
  d.emplace_back("duckdb");
#endif
#if defined(FBMQ_WITH_MYSQL)
  d.emplace_back("mysql");
#endif
#if defined(FBMQ_WITH_POSTGRES)
  d.emplace_back("postgres");
#endif
#if defined(FBMQ_WITH_SQLITE)
  d.emplace_back("sqlite");
#endif
#if defined(FBMQ_WITH_SQLSERVER)
  d.emplace_back("sqlserver");
#endif
  return d;
}

LicenseInfo VerifyLicense(std::string_view token) {
  const std::vector<license::PublicKeyEntry> keys =
      license::DefaultPublicKeys();
  return license::VerifyToken(token, "fbmq", kVersionMajor, keys,
                              license::CurrentUnixSeconds(),
                              license::BuildEpochUnix(),
                              license::RevokedJtis())
      .info;
}

struct Context::Impl {
  license::VerifiedLicense license;
};

Context::Context(ContextOptions options) : impl_(std::make_unique<Impl>()) {
  impl_->license =
      license::ResolveAndVerify(options.license_text, options.license_path);
}
Context::~Context() = default;

LicenseInfo Context::license_info() const { return impl_->license.info; }
Status Context::license_status() const {
  return license::CheckCachedLicense(impl_->license);
}

// ---------------------------------------------------------------------------
// Batches
// ---------------------------------------------------------------------------

std::string_view RecordBatch::attribute(size_t i,
                                        std::string_view key) const {
  const uint32_t begin = attr_begin_[i];
  const uint32_t end = begin + attr_count_[i];
  for (uint32_t a = begin; a < end; ++a) {
    if (Text(attrs_[a].key) == key) return Text(attrs_[a].value);
  }
  return {};
}

size_t Results::record_count() const {
  size_t n = 0;
  for (const RecordBatch& b : batches_) n += b.size();
  return n;
}

class ResultsAccess {
 public:
  static void SetStatus(Results* r, Status s, std::string error = {}) {
    r->status_ = s;
    r->error_ = std::move(error);
  }
  static void SetCounters(Results* r, uint64_t seen, uint64_t matched,
                          uint64_t tagged, uint64_t bad_times) {
    r->seen_ = seen;
    r->matched_ = matched;
    r->tagged_ = tagged;
    r->bad_times_ = bad_times;
  }
  static void SetCursor(Results* r, std::optional<std::string> c) {
    r->cursor_ = std::move(c);
  }
  static std::vector<RecordBatch>& Batches(Results* r) { return r->batches_; }
};

namespace {

constexpr size_t kMaxHeap = size_t{1} << 30;
constexpr char kHex[] = "0123456789abcdef";

bool NeedsJsonEscape(std::string_view s) {
  for (char c : s) {
    const auto u = static_cast<unsigned char>(c);
    if (u < 0x20 || c == '"' || c == '\\') return true;
  }
  return false;
}

void AppendJsonEscaped(std::string_view s, std::string* out) {
  for (char c : s) {
    const auto u = static_cast<unsigned char>(c);
    switch (c) {
      case '"':
        *out += "\\\"";
        break;
      case '\\':
        *out += "\\\\";
        break;
      case '\n':
        *out += "\\n";
        break;
      case '\r':
        *out += "\\r";
        break;
      case '\t':
        *out += "\\t";
        break;
      default:
        if (u < 0x20) {
          *out += "\\u00";
          out->push_back(kHex[u >> 4]);
          out->push_back(kHex[u & 0xF]);
        } else {
          out->push_back(c);
        }
    }
  }
}

void AppendHex(std::string_view bytes, std::string* out) {
  for (char c : bytes) {
    const auto u = static_cast<unsigned char>(c);
    out->push_back(kHex[u >> 4]);
    out->push_back(kHex[u & 0xF]);
  }
}

// A JSON number: -?digits[.digits][e[+-]digits].
bool IsJsonNumber(std::string_view s) {
  size_t i = 0;
  if (i < s.size() && s[i] == '-') ++i;
  const size_t int_start = i;
  while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
  if (i == int_start) return false;
  if (i < s.size() && s[i] == '.') {
    const size_t f = ++i;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
    if (i == f) return false;
  }
  if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
    ++i;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
    const size_t e = i;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
    if (i == e) return false;
  }
  return i == s.size();
}

Span Owned(size_t offset, size_t length) {
  return Span{static_cast<uint32_t>(offset) | kOwnedBit,
              static_cast<uint32_t>(length)};
}

}  // namespace

// Builds batches row by row. A row is written in full, then the filter
// decides; a rejected row is taken back.
class BatchWriter {
 public:
  BatchWriter(const std::vector<std::string>& names, bool json, bool tags,
              size_t probe_words, uint32_t input_index)
      : names_(names),
        json_(json),
        tags_(tags),
        probe_words_(probe_words),
        input_index_(input_index) {
    // Each column's JSON key, written once: "name":
    for (size_t c = 0; c < names_.size(); ++c) {
      std::string k = c == 0 ? "\"" : ",\"";
      AppendJsonEscaped(names_[c], &k);
      k += "\":";
      json_keys_.push_back(std::move(k));
    }
    Reset();
  }

  RecordBatch& batch() { return batch_; }
  bool full() const {
    return batch_.size() == RecordBatch::kCapacity ||
           batch_.heap_.size() >= kMaxHeap;
  }

  // Starts a new empty batch; the column names go first in its buffer.
  // Empties the batch for the next rows. Clearing keeps the arrays'
  // memory, so with a callback one batch is filled again and again. After
  // the batch was moved into the results, the arrays are empty already.
  void Reset() {
    RecordBatch& b = batch_;
    b.timestamps_.clear();
    b.time_flags_.clear();
    b.flags_.clear();
    b.raw_.clear();
    b.byte_offsets_.clear();
    b.line_numbers_.clear();
    b.attr_begin_.clear();
    b.attr_count_.clear();
    b.attrs_.clear();
    b.tags_.clear();
    b.probes_.clear();
    b.heap_.clear();
    batch_.input_index_ = input_index_;
    batch_.probe_words_ = probe_words_;
    batch_.heap_.reserve(size_t{1} << 20);
    key_spans_.clear();
    for (const std::string& n : names_) {
      key_spans_.push_back(Owned(batch_.heap_.size(), n.size()));
      batch_.heap_ += n;
    }
  }

  // Writes the current row of `rows` as a new record and returns its index.
  size_t AddRow(const Rows& rows, uint64_t line, int64_t ts, uint16_t tf) {
    RecordBatch& b = batch_;
    std::string& heap = b.heap_;
    heap_mark_ = heap.size();
    attr_mark_ = b.attrs_.size();
    const size_t row = b.timestamps_.size();
    b.timestamps_.push_back(tf != 0 ? ts : 0);
    b.time_flags_.push_back(tf);
    b.flags_.push_back(kRecordNone);
    b.byte_offsets_.push_back(0);
    b.line_numbers_.push_back(line);
    b.attr_begin_.push_back(static_cast<uint32_t>(b.attrs_.size()));
    const size_t n = rows.column_count();
    pending_.clear();
    const size_t raw_start = heap.size();
    if (json_) heap.push_back('{');
    for (size_t c = 0; c < n; ++c) {
      if (json_) heap += json_keys_[c];
      const ValueType type = rows.type(c);
      if (type == ValueType::kNull) {
        if (json_) heap += "null";
        continue;
      }
      const std::string_view text = rows.text(c);
      size_t at = 0, len = 0;
      switch (type) {
        case ValueType::kInteger:
        case ValueType::kReal:
          if (json_ && !IsJsonNumber(text)) {
            heap.push_back('"');
            at = heap.size();
            AppendJsonEscaped(text, &heap);
            len = heap.size() - at;
            heap.push_back('"');
          } else {
            at = heap.size();
            heap += text;
            len = text.size();
          }
          break;
        case ValueType::kBool: {
          const bool yes = !text.empty() && (text[0] == 't' || text[0] == '1');
          at = heap.size();
          heap += yes ? "true" : "false";
          len = heap.size() - at;
          break;
        }
        case ValueType::kBlob:
          if (json_) heap.push_back('"');
          at = heap.size();
          AppendHex(text, &heap);
          len = heap.size() - at;
          if (json_) heap.push_back('"');
          break;
        default:  // kText
          if (!json_) {
            at = heap.size();
            heap += text;
            len = text.size();
          } else if (!NeedsJsonEscape(text)) {
            heap.push_back('"');
            at = heap.size();
            heap += text;
            len = text.size();
            heap.push_back('"');
          } else {
            heap.push_back('"');
            AppendJsonEscaped(text, &heap);
            heap.push_back('"');
            // The value itself is copied after the raw text.
            pending_.push_back({c, b.attrs_.size()});
          }
      }
      b.attrs_.push_back({key_spans_[c], Owned(at, len)});
    }
    if (json_) {
      heap.push_back('}');
      b.raw_.push_back(Owned(raw_start, heap.size() - raw_start));
    } else {
      b.raw_.push_back(Span{});
    }
    for (const Pending& p : pending_) {
      const std::string_view text = rows.text(p.column);
      b.attrs_[p.attr].value = Owned(heap.size(), text.size());
      heap += text;
    }
    b.attr_count_.push_back(
        static_cast<uint32_t>(b.attrs_.size() - b.attr_begin_.back()));
    if (tags_) b.tags_.push_back(0);
    if (probe_words_ != 0) b.probes_.resize(b.probes_.size() + probe_words_);
    return row;
  }

  void SetTags(size_t row, uint64_t mask) { batch_.tags_[row] = mask; }
  uint64_t* probes(size_t row) {
    return batch_.probes_.data() + row * probe_words_;
  }

  // Takes back the last row.
  void DropRow() {
    RecordBatch& b = batch_;
    b.timestamps_.pop_back();
    b.time_flags_.pop_back();
    b.flags_.pop_back();
    b.byte_offsets_.pop_back();
    b.line_numbers_.pop_back();
    b.attr_begin_.pop_back();
    b.attr_count_.pop_back();
    b.raw_.pop_back();
    b.attrs_.resize(attr_mark_);
    b.heap_.resize(heap_mark_);
    if (tags_) b.tags_.pop_back();
    if (probe_words_ != 0) b.probes_.resize(b.probes_.size() - probe_words_);
  }

 private:
  struct Pending {
    size_t column;
    size_t attr;
  };
  const std::vector<std::string>& names_;
  bool json_, tags_;
  size_t probe_words_;
  uint32_t input_index_;
  std::vector<std::string> json_keys_;
  std::vector<Span> key_spans_;
  std::vector<Pending> pending_;
  RecordBatch batch_;
  size_t heap_mark_ = 0, attr_mark_ = 0;
};

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------

struct Session::Impl {
  const Context::Impl* ctx = nullptr;
  SessionSpec spec;
  CompiledFilter filter;
  // With tags or probes: part 0 is the filter, part k is tag k - 1.
  std::vector<CompiledFilter> parts;
  std::vector<CompiledFilter> probes;
  size_t probe_words = 0;
  bool explain = false;

  std::string Sql(const ReadRequest& req, const internal::Dialect& d) const {
    internal::ReadSql r;
    r.table = spec.source.table;
    r.columns = &spec.source.columns;
    r.query = spec.source.query;
    r.cursor_column = spec.source.cursor_column;
    r.has_after = req.after.has_value();
    r.limit = req.max_rows;
    return internal::BuildReadSql(r, d);
  }
};

namespace {

Result<std::unique_ptr<Connection>> Open(const SourceSpec& s,
                                         std::string* error) {
#if defined(FBMQ_WITH_SQLITE)
  if (s.driver == "sqlite") return internal::OpenSqlite(s.connection, error);
#endif
#if defined(FBMQ_WITH_POSTGRES)
  if (s.driver == "postgres") {
    return internal::OpenPostgres(s.connection, error);
  }
#endif
#if defined(FBMQ_WITH_SQLSERVER)
  if (s.driver == "sqlserver") {
    return internal::OpenSqlServer(s.connection, error);
  }
#endif
#if defined(FBMQ_WITH_MYSQL)
  if (s.driver == "mysql") return internal::OpenMysql(s.connection, error);
#endif
#if defined(FBMQ_WITH_DUCKDB)
  if (s.driver == "duckdb") return internal::OpenDuckdb(s.connection, error);
#endif
  (void)s;
  error->assign("no such driver in this build");
  return Status(StatusCode::kNotFound);
}

bool KnownDriver(std::string_view driver) {
  const std::vector<std::string> d = Drivers();
  return std::find(d.begin(), d.end(), driver) != d.end();
}

// A cursor is "<kind>:<value>": i an integer, r a real, t anything else as
// text. The kind lets the next read compare the column with a value of the
// same type; the value is exact (see Rows::exact_text).
std::string CursorToken(const Rows& rows, size_t c) {
  const ValueType t = rows.type(c);
  const char kind =
      t == ValueType::kInteger ? 'i' : (t == ValueType::kReal ? 'r' : 't');
  std::string token(1, kind);
  token.push_back(':');
  token += rows.exact_text(c);
  return token;
}

// Reads a cursor token back into a parameter. False when it is not one
// that fbmq made.
bool ParseCursor(std::string_view token, internal::Param* out) {
  if (token.size() < 2 || token[1] != ':') return false;
  const std::string_view v = token.substr(2);
  switch (token[0]) {
    case 'i': {
      int64_t n = 0;
      const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
      if (ec != std::errc() || ptr != v.data() + v.size()) return false;
      out->type = ValueType::kInteger;
      break;
    }
    case 'r': {
      // PostgreSQL numerics can hold more digits, or larger numbers, than
      // a double; the text stays exact, and only SQLite reads a double.
      // NaN and Infinity are values too (PostgreSQL sorts NaN last).
      const bool special = v == "NaN" || v == "Infinity" || v == "-Infinity";
      if (!special && (v.empty() || v.find_first_not_of("0123456789.eE+-") !=
                                        std::string_view::npos)) {
        return false;
      }
      out->type = ValueType::kReal;
      break;
    }
    case 't':
      out->type = ValueType::kText;
      break;
    default:
      return false;
  }
  out->text.assign(v);
  return true;
}

}  // namespace

Session::Session(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Session::~Session() = default;

Result<std::unique_ptr<Session>> Session::Create(const Context& ctx,
                                                 SessionSpec spec) {
  const Status lic = ctx.license_status();
  if (!lic.ok()) return lic;
  const SourceSpec& src = spec.source;
  if (!KnownDriver(src.driver)) return Status(StatusCode::kNotFound);
  if (src.table.empty() == src.query.empty()) {
    return Status(StatusCode::kInvalidArgument);
  }
  if (!src.query.empty() && !src.columns.empty()) {
    return Status(StatusCode::kInvalidArgument);
  }
  if (spec.tags.size() > kMaxTags || spec.probes.size() > kMaxProbes) {
    return Status(StatusCode::kLimitExceeded);
  }
  if (src.time_offset_minutes < -24 * 60 ||
      src.time_offset_minutes > 24 * 60) {
    return Status(StatusCode::kInvalidArgument);
  }

  auto impl = std::make_unique<Impl>();
  impl->ctx = ctx.impl();
  // Checks every name and the query shape now, so a bad config fails here
  // and not at the first read.
  {
    ReadRequest probe_req;
    probe_req.after = std::string();
    probe_req.max_rows = 1;
    impl->spec = spec;
    if (impl->Sql(probe_req, internal::DialectFor(src.driver)).empty()) {
      return Status(StatusCode::kInvalidArgument);
    }
  }
  bool reads_raw = false;
  Result<CompiledFilter> f = CompiledFilter::Compile(spec.filter);
  if (!f.ok()) return f.status();
  reads_raw |= f->reads_raw();
  impl->filter = std::move(*f);
  impl->explain = !spec.probes.empty();
  if (!spec.tags.empty() || impl->explain) {
    Result<CompiledFilter> f0 = CompiledFilter::Compile(spec.filter);
    if (!f0.ok()) return f0.status();
    impl->parts.push_back(std::move(*f0));
    for (const Filter& t : spec.tags) {
      Result<CompiledFilter> ct = CompiledFilter::Compile(t);
      if (!ct.ok()) return ct.status();
      reads_raw |= ct->reads_raw();
      impl->parts.push_back(std::move(*ct));
    }
  }
  for (const Filter& p : spec.probes) {
    Result<CompiledFilter> cp = CompiledFilter::Compile(p);
    if (!cp.ok()) return cp.status();
    reads_raw |= cp->reads_raw();
    impl->probes.push_back(std::move(*cp));
  }
  impl->probe_words = (impl->probes.size() + 63) / 64;
  if (reads_raw && spec.raw == RawText::kNone) {
    return Status(StatusCode::kUnsupported);
  }
  return std::unique_ptr<Session>(new Session(std::move(impl)));
}

std::string Session::Sql(const ReadRequest& request) const {
  return impl_->Sql(request, internal::DialectFor(impl_->spec.source.driver));
}

Results Session::Read(const ReadRequest& request) const {
  return Read(request, nullptr);
}

Results Session::Read(const ReadRequest& request,
                      const BatchCallback& on_batch) const {
  Results out;
  const Impl& s = *impl_;
  const SourceSpec& src = s.spec.source;
  const Status lic = license::CheckCachedLicense(s.ctx->license);
  if (!lic.ok()) {
    ResultsAccess::SetStatus(&out, lic);
    return out;
  }
  if (request.after.has_value() && src.cursor_column.empty()) {
    ResultsAccess::SetStatus(&out, Status(StatusCode::kInvalidArgument),
                             "after needs a cursor column");
    return out;
  }

  std::string error;
  Result<std::unique_ptr<Connection>> conn = Open(src, &error);
  if (!conn.ok()) {
    ResultsAccess::SetStatus(&out, conn.status(), error);
    return out;
  }
  const std::string sql = s.Sql(request, internal::DialectFor(src.driver));
  std::vector<internal::Param> params;
  if (request.after.has_value()) {
    internal::Param p;
    if (!ParseCursor(*request.after, &p)) {
      ResultsAccess::SetStatus(&out, Status(StatusCode::kInvalidArgument),
                               "after is not a cursor that fbmq returned");
      return out;
    }
    params.push_back(std::move(p));
  }
  Result<std::unique_ptr<Rows>> rows_or = (*conn)->Query(sql, params, &error);
  if (!rows_or.ok()) {
    ResultsAccess::SetStatus(&out, rows_or.status(), error);
    return out;
  }
  Rows& rows = **rows_or;

  // Where the time and cursor columns are among the rows' columns.
  std::vector<std::string> names;
  names.reserve(rows.column_count());
  for (size_t c = 0; c < rows.column_count(); ++c) {
    names.emplace_back(rows.column_name(c));
  }
  auto index_of = [&names](std::string_view name) -> ptrdiff_t {
    for (size_t c = 0; c < names.size(); ++c) {
      if (names[c] == name) return static_cast<ptrdiff_t>(c);
    }
    return -1;
  };
  const ptrdiff_t time_col =
      src.time_column.empty() ? -1 : index_of(src.time_column);
  const ptrdiff_t cursor_col =
      src.cursor_column.empty() ? -1 : index_of(src.cursor_column);
  if ((!src.time_column.empty() && time_col < 0) ||
      (!src.cursor_column.empty() && cursor_col < 0)) {
    ResultsAccess::SetStatus(&out, Status(StatusCode::kInvalidArgument),
                             "the time or cursor column is not read");
    return out;
  }

  const bool tagged = !s.parts.empty();
  BatchWriter writer(names, s.spec.raw == RawText::kJson, tagged,
                     s.probe_words, request.input_index);
  std::vector<RecordBatch>& collected = ResultsAccess::Batches(&out);
  uint64_t seen = 0, matched = 0, tag_only = 0, bad_times = 0;
  std::optional<std::string> cursor;
  bool stopped = false;
  auto flush = [&]() {
    if (writer.batch().empty()) return;
    if (on_batch) {
      if (on_batch(writer.batch()) == Action::kStopAll) stopped = true;
    } else {
      collected.push_back(std::move(writer.batch()));
    }
    writer.Reset();
  };

  Status status = Status::Ok();
  while (!stopped) {
    bool has_row = false;
    status = rows.Next(&has_row, &error);
    if (!status.ok() || !has_row) break;
    ++seen;
    if (cursor_col >= 0) {
      const auto c = static_cast<size_t>(cursor_col);
      if (rows.type(c) == ValueType::kBlob) {
        status = Status(StatusCode::kInvalidArgument);
        error = "the cursor column holds a blob";
        break;
      }
      // The WHERE leaves NULL cursor values out; this is only a guard.
      if (rows.type(c) != ValueType::kNull) cursor = CursorToken(rows, c);
    }
    int64_t ts = 0;
    uint16_t tf = kTimeNone;
    if (time_col >= 0) {
      const auto c = static_cast<size_t>(time_col);
      bool ok = true;
      switch (rows.type(c)) {
        case ValueType::kNull:
          break;
        case ValueType::kInteger:
          ok = internal::EpochToNs(rows.integer(c), src.time_unit, &ts);
          tf = ok ? (kTimePresent | kTimeEpoch) : kTimeNone;
          break;
        case ValueType::kReal:
          ok = internal::EpochToNs(rows.real(c), src.time_unit, &ts);
          tf = ok ? (kTimePresent | kTimeEpoch) : kTimeNone;
          break;
        case ValueType::kText: {
          int64_t secs = 0, frac = 0;
          bool zone = false;
          switch (rows.time(c, &secs, &frac, &zone)) {
            case Rows::TimeKind::kValue:
              ok = internal::WallTimeToNs(secs, frac, zone,
                                          src.time_offset_minutes, &ts, &tf);
              break;
            case Rows::TimeKind::kNoTime:
              ok = false;
              break;
            case Rows::TimeKind::kNotATime:
              ok = internal::ParseTimeText(rows.text(c),
                                           src.time_offset_minutes,
                                           src.time_unit, &ts, &tf);
              break;
          }
          if (!ok) tf = kTimeNone;
          break;
        }
        case ValueType::kBlob:
        case ValueType::kBool:
          ok = false;
          break;
      }
      if (!ok) ++bad_times;
    }
    const size_t row = writer.AddRow(rows, seen, ts, tf);
    const RecordBatch& b = writer.batch();
    bool keep = true;
    bool passed = true;
    if (tagged) {
      uint64_t mask = 0;
      for (size_t k = 0; k < s.parts.size(); ++k) {
        if (s.parts[k].Matches(b, row)) mask |= uint64_t{1} << k;
      }
      writer.SetTags(row, mask);
      passed = (mask & 1) != 0;
      keep = s.explain || mask != 0;
      if (!s.probes.empty()) {
        uint64_t* bits = writer.probes(row);
        for (size_t k = 0; k < s.probes.size(); ++k) {
          if (s.probes[k].Matches(b, row)) bits[k / 64] |= uint64_t{1}
                                                           << (k % 64);
        }
      }
    } else if (!s.filter.match_all()) {
      passed = s.filter.Matches(b, row);
      keep = passed;
    }
    if (passed) {
      ++matched;
    } else if (keep && !s.explain) {
      ++tag_only;
    }
    if (!keep) {
      writer.DropRow();
      continue;
    }
    if (writer.full()) flush();
  }
  if (status.ok()) flush();
  ResultsAccess::SetCounters(&out, seen, matched, tag_only, bad_times);
  // After an error, rows read since the last delivered batch were not
  // delivered: no cursor, so the caller cannot skip them.
  if (status.ok()) ResultsAccess::SetCursor(&out, std::move(cursor));
  if (!status.ok()) {
    ResultsAccess::SetStatus(&out, status, error);
  } else if (stopped) {
    ResultsAccess::SetStatus(&out, Status(StatusCode::kCancelled));
  }
  return out;
}

}  // namespace fbmq
