// Author: Ioannis Brant-Ioannidis

// The DuckDB driver, over DuckDB's C API.
//
// The database file is opened read-only, with external access off (so a
// query cannot read other files or URLs with read_csv, read_parquet or
// ATTACH), no extension installed or loaded on its own, and the
// configuration locked, so no SET can turn any of it back on. A statement
// must be exactly one SELECT. Rows stream in chunks, so memory stays
// bounded however large the result.
//
// A read-only open fails while another process has the file open for
// writing: DuckDB allows one writer, or many readers.

#include <duckdb.h>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "src/drivers/driver.h"

namespace fbmq::internal {

namespace {

// Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm).
void CivilFromDays(int64_t z, int64_t* y, unsigned* m, unsigned* d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const auto doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  *d = doy - (153 * mp + 2) / 5 + 1;
  *m = mp < 10 ? mp + 3 : mp - 9;
  *y = static_cast<int64_t>(yoe) + era * 400 + (*m <= 2 ? 1 : 0);
}

// Writes v with at least `width` characters, zero-padded after any minus
// sign: what printf's "%0*lld" writes, without its cost per call. Returns
// the end of what it wrote; p needs room for 21 characters or `width`.
char* PutPadded(char* p, int64_t v, int width) {
  uint64_t u = static_cast<uint64_t>(v);
  if (v < 0) {
    *p++ = '-';
    u = ~u + 1;
    --width;
  }
  char digits[20];
  int n = 0;
  do {
    digits[n++] = static_cast<char>('0' + u % 10);
    u /= 10;
  } while (u != 0);
  for (int i = n; i < width; ++i) *p++ = '0';
  while (n > 0) *p++ = digits[--n];
  return p;
}

// Two digits, for a value from 0 to 99.
char* Put2(char* p, unsigned v) {
  *p++ = static_cast<char>('0' + v / 10);
  *p++ = static_cast<char>('0' + v % 10);
  return p;
}

char* PutDate(char* p, int64_t days) {
  int64_t y = 0;
  unsigned m = 0;
  unsigned d = 0;
  CivilFromDays(days, &y, &m, &d);
  p = PutPadded(p, y, 4);
  *p++ = '-';
  p = Put2(p, m);
  *p++ = '-';
  return Put2(p, d);
}

void AppendDate(int64_t days, std::string* out) {
  char buf[32];
  out->append(buf, static_cast<size_t>(PutDate(buf, days) - buf));
}

// A time of `units` since 1970, `per_second` units a second, as whole
// seconds and the units after them (from 0).
void SplitUnits(int64_t units, int64_t per_second, int64_t* secs,
                int64_t* frac) {
  *secs = units / per_second;
  *frac = units % per_second;
  if (*frac < 0) {
    *frac += per_second;
    --*secs;
  }
}

// A time of `units` since 1970, `per_second` units a second, written with
// `digits` fraction digits.
void AppendTimestamp(int64_t units, int64_t per_second, int digits,
                     std::string* out) {
  int64_t secs = 0;
  int64_t frac = 0;
  SplitUnits(units, per_second, &secs, &frac);
  int64_t days = secs / 86400;
  int64_t rem = secs % 86400;
  if (rem < 0) {
    rem += 86400;
    --days;
  }
  // Date (at most 21), time (9) and fraction (at most 10).
  char buf[48];
  char* p = PutDate(buf, days);
  *p++ = 'T';
  p = Put2(p, static_cast<unsigned>(rem / 3600));
  *p++ = ':';
  p = Put2(p, static_cast<unsigned>(rem / 60 % 60));
  *p++ = ':';
  p = Put2(p, static_cast<unsigned>(rem % 60));
  if (digits > 0) {
    *p++ = '.';
    p = PutPadded(p, frac, digits);
  }
  out->append(buf, static_cast<size_t>(p - buf));
}

// A 128-bit integer as decimal text.
void AppendHuge(duckdb_hugeint h, std::string* out) {
  const bool negative = h.upper < 0;
  auto hi = static_cast<uint64_t>(h.upper);
  uint64_t lo = h.lower;
  if (negative) {
    lo = ~lo + 1;
    hi = ~hi + (lo == 0 ? 1 : 0);
  }
  // Divided by ten in 32-bit parts: not every compiler has a 128-bit type.
  uint32_t part[4] = {static_cast<uint32_t>(hi >> 32), static_cast<uint32_t>(hi),
                      static_cast<uint32_t>(lo >> 32), static_cast<uint32_t>(lo)};
  char buf[48];
  char* p = buf + sizeof(buf);
  do {
    uint64_t rem = 0;
    for (uint32_t& x : part) {
      const uint64_t cur = (rem << 32) | x;
      x = static_cast<uint32_t>(cur / 10);
      rem = cur % 10;
    }
    *--p = static_cast<char>('0' + static_cast<int>(rem));
  } while ((part[0] | part[1] | part[2] | part[3]) != 0);
  if (negative) *--p = '-';
  out->append(p, static_cast<size_t>(buf + sizeof(buf) - p));
}

// An integer with `scale` digits after the point.
void AppendScaled(std::string digits, int scale, std::string* out) {
  bool negative = false;
  if (!digits.empty() && digits[0] == '-') {
    negative = true;
    digits.erase(0, 1);
  }
  if (scale > 0) {
    if (digits.size() <= static_cast<size_t>(scale)) {
      digits.insert(0, static_cast<size_t>(scale) - digits.size() + 1, '0');
    }
    digits.insert(digits.size() - static_cast<size_t>(scale), 1, '.');
  }
  if (negative) out->push_back('-');
  out->append(digits);
}

struct Column {
  std::string name;
  duckdb_type id = DUCKDB_TYPE_INVALID;
  ValueType type = ValueType::kText;
  // DECIMAL.
  duckdb_type storage = DUCKDB_TYPE_INVALID;
  int scale = 0;
  // ENUM: its values.
  std::vector<std::string> labels;
};

bool Supported(duckdb_type id) {
  switch (id) {
    case DUCKDB_TYPE_BOOLEAN:
    case DUCKDB_TYPE_TINYINT:
    case DUCKDB_TYPE_SMALLINT:
    case DUCKDB_TYPE_INTEGER:
    case DUCKDB_TYPE_BIGINT:
    case DUCKDB_TYPE_UTINYINT:
    case DUCKDB_TYPE_USMALLINT:
    case DUCKDB_TYPE_UINTEGER:
    case DUCKDB_TYPE_UBIGINT:
    case DUCKDB_TYPE_HUGEINT:
    case DUCKDB_TYPE_FLOAT:
    case DUCKDB_TYPE_DOUBLE:
    case DUCKDB_TYPE_DECIMAL:
    case DUCKDB_TYPE_VARCHAR:
    case DUCKDB_TYPE_BLOB:
    case DUCKDB_TYPE_DATE:
    case DUCKDB_TYPE_TIMESTAMP:
    case DUCKDB_TYPE_TIMESTAMP_S:
    case DUCKDB_TYPE_TIMESTAMP_MS:
    case DUCKDB_TYPE_TIMESTAMP_NS:
    case DUCKDB_TYPE_TIMESTAMP_TZ:
    case DUCKDB_TYPE_UUID:
    case DUCKDB_TYPE_ENUM:
      return true;
    default:
      return false;
  }
}

class DuckRows final : public Rows {
 public:
  DuckRows(duckdb_connection conn, duckdb_result result,
           std::vector<Column> columns)
      : conn_(conn), result_(result), columns_(std::move(columns)) {
    values_.resize(columns_.size());
    nulls_.resize(columns_.size());
    ints_.resize(columns_.size());
    reals_.resize(columns_.size());
    huge_.resize(columns_.size());
    data_.resize(columns_.size());
    time_.resize(columns_.size());
    secs_.resize(columns_.size());
    frac_ns_.resize(columns_.size());
    zone_.resize(columns_.size());
    validity_.resize(columns_.size());
  }
  ~DuckRows() override {
    if (!done_) duckdb_interrupt(conn_);
    if (chunk_ != nullptr) duckdb_destroy_data_chunk(&chunk_);
    duckdb_destroy_result(&result_);
  }

  Status Next(bool* has_row, std::string* error) override {
    ++row_;
    while (chunk_ == nullptr || row_ >= size_) {
      if (chunk_ != nullptr) duckdb_destroy_data_chunk(&chunk_);
      chunk_ = duckdb_fetch_chunk(result_);
      row_ = 0;
      if (chunk_ == nullptr) {
        done_ = true;
        *has_row = false;
        const char* e = duckdb_result_error(&result_);
        if (e != nullptr && *e != '\0') {
          error->assign(e);
          return Status(StatusCode::kSourceError);
        }
        return Status::Ok();
      }
      size_ = duckdb_data_chunk_get_size(chunk_);
      // Each column's data and validity, once a chunk rather than once a
      // value.
      for (size_t c = 0; c < columns_.size(); ++c) {
        duckdb_vector v =
            duckdb_data_chunk_get_vector(chunk_, static_cast<idx_t>(c));
        data_[c] = duckdb_vector_get_data(v);
        validity_[c] = duckdb_vector_get_validity(v);
      }
    }
    for (size_t c = 0; c < columns_.size(); ++c) Read(c);
    *has_row = true;
    return Status::Ok();
  }

  size_t column_count() const override { return columns_.size(); }
  std::string_view column_name(size_t c) const override {
    return columns_[c].name;
  }
  ValueType type(size_t c) const override {
    if (nulls_[c]) return ValueType::kNull;
    return huge_[c] ? ValueType::kReal : columns_[c].type;
  }
  std::string_view text(size_t c) const override { return values_[c]; }
  int64_t integer(size_t c) const override { return ints_[c]; }
  double real(size_t c) const override { return reals_[c]; }
  // A FLOAT compared with a wider type: 0.1 is stored as 0.10000000149011612.
  TimeKind time(size_t c, int64_t* secs, int64_t* frac_ns,
                bool* has_zone) const override {
    *secs = secs_[c];
    *frac_ns = frac_ns_[c];
    *has_zone = zone_[c];
    return time_[c];
  }
  std::string exact_text(size_t c) const override {
    if (columns_[c].id != DUCKDB_TYPE_FLOAT || !std::isfinite(reals_[c])) {
      return values_[c];
    }
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof(buf), reals_[c]);
    return std::string(buf, r.ptr);
  }

 private:
  template <typename T>
  T At(size_t c) const {
    return static_cast<const T*>(data_[c])[row_];
  }

  void Integer(size_t c, int64_t v) {
    ints_[c] = v;
    char buf[24];
    const auto r = std::to_chars(buf, buf + sizeof(buf), v);
    values_[c].assign(buf, r.ptr);
  }

  void Read(size_t c) {
    uint64_t* validity = validity_[c];
    nulls_[c] = validity != nullptr && !duckdb_validity_row_is_valid(validity, row_);
    huge_[c] = false;
    time_[c] = TimeKind::kNotATime;
    std::string& out = values_[c];
    out.clear();
    if (nulls_[c]) return;
    const Column& col = columns_[c];
    switch (col.id) {
      case DUCKDB_TYPE_BOOLEAN:
        out = At<bool>(c) ? "t" : "f";
        break;
      case DUCKDB_TYPE_TINYINT:
        Integer(c, At<int8_t>(c));
        break;
      case DUCKDB_TYPE_SMALLINT:
        Integer(c, At<int16_t>(c));
        break;
      case DUCKDB_TYPE_INTEGER:
        Integer(c, At<int32_t>(c));
        break;
      case DUCKDB_TYPE_BIGINT:
        Integer(c, At<int64_t>(c));
        break;
      case DUCKDB_TYPE_UTINYINT:
        Integer(c, At<uint8_t>(c));
        break;
      case DUCKDB_TYPE_USMALLINT:
        Integer(c, At<uint16_t>(c));
        break;
      case DUCKDB_TYPE_UINTEGER:
        Integer(c, At<uint32_t>(c));
        break;
      case DUCKDB_TYPE_UBIGINT: {
        const uint64_t u = At<uint64_t>(c);
        if (u <= static_cast<uint64_t>(INT64_MAX)) {
          Integer(c, static_cast<int64_t>(u));
        } else {
          // Above int64: a real, whose text stays exact for a cursor.
          huge_[c] = true;
          reals_[c] = static_cast<double>(u);
          out = std::to_string(u);
        }
        break;
      }
      case DUCKDB_TYPE_HUGEINT: {
        const duckdb_hugeint h = At<duckdb_hugeint>(c);
        AppendHuge(h, &out);
        if ((h.upper == 0 && h.lower <= static_cast<uint64_t>(INT64_MAX)) ||
            (h.upper == -1 && h.lower >= static_cast<uint64_t>(INT64_MAX) + 1)) {
          ints_[c] = static_cast<int64_t>(h.lower);
        } else {
          huge_[c] = true;
          reals_[c] = std::strtod(out.c_str(), nullptr);
        }
        break;
      }
      case DUCKDB_TYPE_FLOAT:
      case DUCKDB_TYPE_DOUBLE: {
        const double d = col.id == DUCKDB_TYPE_FLOAT ? At<float>(c) : At<double>(c);
        reals_[c] = d;
        if (std::isnan(d)) {
          out = "NaN";
        } else if (std::isinf(d)) {
          out = d > 0 ? "Infinity" : "-Infinity";
        } else {
          char buf[32];
          // A FLOAT with its own shortest digits.
          const auto r = col.id == DUCKDB_TYPE_FLOAT
                             ? std::to_chars(buf, buf + sizeof(buf),
                                             static_cast<float>(d))
                             : std::to_chars(buf, buf + sizeof(buf), d);
          out.assign(buf, r.ptr);
        }
        break;
      }
      case DUCKDB_TYPE_DECIMAL: {
        std::string digits;
        switch (col.storage) {
          case DUCKDB_TYPE_SMALLINT:
            digits = std::to_string(At<int16_t>(c));
            break;
          case DUCKDB_TYPE_INTEGER:
            digits = std::to_string(At<int32_t>(c));
            break;
          case DUCKDB_TYPE_BIGINT:
            digits = std::to_string(At<int64_t>(c));
            break;
          default:
            AppendHuge(At<duckdb_hugeint>(c), &digits);
            break;
        }
        AppendScaled(std::move(digits), col.scale, &out);
        reals_[c] = std::strtod(out.c_str(), nullptr);
        break;
      }
      case DUCKDB_TYPE_VARCHAR:
      case DUCKDB_TYPE_BLOB: {
        duckdb_string_t s = At<duckdb_string_t>(c);
        out.assign(duckdb_string_t_data(&s), duckdb_string_t_length(s));
        break;
      }
      case DUCKDB_TYPE_DATE: {
        // An infinite date is a day far outside any time fbmq can hold, so
        // as a value it fails just as its text would.
        const int64_t days = At<duckdb_date>(c).days;
        AppendDate(days, &out);
        time_[c] = TimeKind::kValue;
        secs_[c] = days * 86400;
        frac_ns_[c] = 0;
        zone_[c] = false;
        break;
      }
      case DUCKDB_TYPE_TIMESTAMP:
        Stamp(c, At<duckdb_timestamp>(c).micros, 1000000, 6, false);
        break;
      case DUCKDB_TYPE_TIMESTAMP_TZ:
        Stamp(c, At<duckdb_timestamp>(c).micros, 1000000, 6, true);
        break;
      case DUCKDB_TYPE_TIMESTAMP_S:
        Stamp(c, At<int64_t>(c), 1, 0, false);
        break;
      case DUCKDB_TYPE_TIMESTAMP_MS:
        Stamp(c, At<int64_t>(c), 1000, 3, false);
        break;
      case DUCKDB_TYPE_TIMESTAMP_NS:
        Stamp(c, At<int64_t>(c), 1000000000, 9, false);
        break;
      case DUCKDB_TYPE_UUID: {
        // Stored with the top bit flipped, so UUIDs sort as text does.
        duckdb_hugeint h = At<duckdb_hugeint>(c);
        const uint64_t hi = static_cast<uint64_t>(h.upper) ^ (uint64_t{1} << 63);
        char buf[40];
        std::snprintf(buf, sizeof(buf), "%08x-%04x-%04x-%04x-%012llx",
                      static_cast<unsigned>(hi >> 32),
                      static_cast<unsigned>((hi >> 16) & 0xFFFF),
                      static_cast<unsigned>(hi & 0xFFFF),
                      static_cast<unsigned>(h.lower >> 48),
                      static_cast<unsigned long long>(h.lower & 0xFFFFFFFFFFFFULL));
        out = buf;
        break;
      }
      case DUCKDB_TYPE_ENUM: {
        uint64_t i = 0;
        switch (col.storage) {
          case DUCKDB_TYPE_UTINYINT:
            i = At<uint8_t>(c);
            break;
          case DUCKDB_TYPE_USMALLINT:
            i = At<uint16_t>(c);
            break;
          default:
            i = At<uint32_t>(c);
            break;
        }
        if (i < col.labels.size()) out = col.labels[i];
        break;
      }
      default:
        break;
    }
  }

  // A time's text, and the same time as a value. DuckDB's infinite times
  // are the largest and smallest values.
  void Stamp(size_t c, int64_t units, int64_t per_second, int digits,
             bool utc) {
    std::string& out = values_[c];
    if (units == INT64_MAX) {
      out = "infinity";
      time_[c] = TimeKind::kNoTime;
    } else if (units == -INT64_MAX) {
      out = "-infinity";
      time_[c] = TimeKind::kNoTime;
    } else {
      AppendTimestamp(units, per_second, digits, &out);
      if (utc) out.push_back('Z');
      int64_t frac = 0;
      SplitUnits(units, per_second, &secs_[c], &frac);
      frac_ns_[c] = frac * (1000000000 / per_second);
      zone_[c] = utc;
      time_[c] = TimeKind::kValue;
    }
  }

  duckdb_connection conn_;
  duckdb_result result_;
  std::vector<Column> columns_;
  duckdb_data_chunk chunk_ = nullptr;
  idx_t size_ = 0;
  idx_t row_ = 0;
  bool done_ = false;
  std::vector<std::string> values_;
  std::vector<bool> nulls_;
  std::vector<int64_t> ints_;
  std::vector<double> reals_;
  std::vector<bool> huge_;
  // The current chunk's vectors.
  std::vector<void*> data_;
  std::vector<uint64_t*> validity_;
  // The current row's dates and times as values.
  std::vector<TimeKind> time_;
  std::vector<int64_t> secs_;
  std::vector<int64_t> frac_ns_;
  std::vector<bool> zone_;
};

class DuckConnection final : public Connection {
 public:
  DuckConnection(duckdb_database db, duckdb_connection conn)
      : db_(db), conn_(conn) {}
  ~DuckConnection() override {
    duckdb_disconnect(&conn_);
    duckdb_close(&db_);
  }

  Result<std::unique_ptr<Rows>> Query(std::string_view sql,
                                      std::span<const Param> params,
                                      std::string* error) override {
    const std::string text(sql);
    duckdb_extracted_statements stmts = nullptr;
    const idx_t count = duckdb_extract_statements(conn_, text.c_str(), &stmts);
    if (count == 0) {
      const char* e = duckdb_extract_statements_error(stmts);
      error->assign(e != nullptr ? e : "the query is empty");
      duckdb_destroy_extracted(&stmts);
      return Status(StatusCode::kInvalidArgument);
    }
    if (count != 1) {
      duckdb_destroy_extracted(&stmts);
      error->assign("only one statement is allowed");
      return Status(StatusCode::kInvalidArgument);
    }
    duckdb_prepared_statement prep = nullptr;
    const duckdb_state ps =
        duckdb_prepare_extracted_statement(conn_, stmts, 0, &prep);
    duckdb_destroy_extracted(&stmts);
    if (ps != DuckDBSuccess) {
      const char* e = duckdb_prepare_error(prep);
      error->assign(e != nullptr ? e : "cannot prepare the query");
      duckdb_destroy_prepare(&prep);
      return Status(StatusCode::kSourceError);
    }
    if (duckdb_prepared_statement_type(prep) != DUCKDB_STATEMENT_TYPE_SELECT) {
      duckdb_destroy_prepare(&prep);
      error->assign("only read-only statements are allowed");
      return Status(StatusCode::kInvalidArgument);
    }
    for (size_t i = 0; i < params.size(); ++i) {
      const Param& p = params[i];
      const auto n = static_cast<idx_t>(i + 1);
      duckdb_state bs = DuckDBError;
      if (p.type == ValueType::kInteger) {
        int64_t v = 0;
        const auto [ptr, ec] =
            std::from_chars(p.text.data(), p.text.data() + p.text.size(), v);
        if (ec == std::errc() && ptr == p.text.data() + p.text.size()) {
          bs = duckdb_bind_int64(prep, n, v);
        }
      } else {
        // As text, which DuckDB casts to the type the comparison needs.
        bs = duckdb_bind_varchar_length(prep, n, p.text.data(), p.text.size());
      }
      if (bs != DuckDBSuccess) {
        duckdb_destroy_prepare(&prep);
        error->assign("the cursor does not fit the column");
        return Status(StatusCode::kSourceError);
      }
    }
    duckdb_result result{};
    const duckdb_state es = duckdb_execute_prepared_streaming(prep, &result);
    duckdb_destroy_prepare(&prep);
    if (es != DuckDBSuccess) {
      const char* e = duckdb_result_error(&result);
      error->assign(e != nullptr ? e : "the query failed");
      duckdb_destroy_result(&result);
      return Status(StatusCode::kSourceError);
    }
    const idx_t n = duckdb_column_count(&result);
    std::vector<Column> columns(n);
    for (idx_t c = 0; c < n; ++c) {
      Column& col = columns[c];
      const char* name = duckdb_column_name(&result, c);
      col.name = name != nullptr ? name : "";
      duckdb_logical_type t = duckdb_column_logical_type(&result, c);
      col.id = duckdb_get_type_id(t);
      if (col.id == DUCKDB_TYPE_DECIMAL) {
        col.storage = duckdb_decimal_internal_type(t);
        col.scale = duckdb_decimal_scale(t);
      } else if (col.id == DUCKDB_TYPE_ENUM) {
        col.storage = duckdb_enum_internal_type(t);
        const uint32_t size = duckdb_enum_dictionary_size(t);
        col.labels.reserve(size);
        for (uint32_t i = 0; i < size; ++i) {
          char* label = duckdb_enum_dictionary_value(t, i);
          col.labels.emplace_back(label != nullptr ? label : "");
          duckdb_free(label);
        }
      }
      duckdb_destroy_logical_type(&t);
      switch (col.id) {
        case DUCKDB_TYPE_BOOLEAN:
          col.type = ValueType::kBool;
          break;
        case DUCKDB_TYPE_TINYINT:
        case DUCKDB_TYPE_SMALLINT:
        case DUCKDB_TYPE_INTEGER:
        case DUCKDB_TYPE_BIGINT:
        case DUCKDB_TYPE_UTINYINT:
        case DUCKDB_TYPE_USMALLINT:
        case DUCKDB_TYPE_UINTEGER:
        case DUCKDB_TYPE_UBIGINT:
        case DUCKDB_TYPE_HUGEINT:
          col.type = ValueType::kInteger;
          break;
        case DUCKDB_TYPE_FLOAT:
        case DUCKDB_TYPE_DOUBLE:
        case DUCKDB_TYPE_DECIMAL:
          col.type = ValueType::kReal;
          break;
        case DUCKDB_TYPE_BLOB:
          col.type = ValueType::kBlob;
          break;
        default:
          col.type = ValueType::kText;
          break;
      }
      if (!Supported(col.id)) {
        duckdb_destroy_result(&result);
        error->assign("column " + col.name +
                      " has a type fbmq does not read: cast it to VARCHAR "
                      "in the query");
        return Status(StatusCode::kUnsupported);
      }
    }
    return std::unique_ptr<Rows>(
        std::make_unique<DuckRows>(conn_, result, std::move(columns)));
  }

 private:
  duckdb_database db_;
  duckdb_connection conn_;
};

bool Set(duckdb_config config, const char* name, const char* value,
         std::string* error) {
  if (duckdb_set_config(config, name, value) != DuckDBSuccess) {
    error->assign(std::string("cannot set ") + name);
    return false;
  }
  return true;
}

}  // namespace

Result<std::unique_ptr<Connection>> OpenDuckdb(std::string_view path,
                                               std::string* error) {
  const std::string file(path);
  if (file.empty() || file == ":memory:") {
    error->assign("the connection must be the path of a DuckDB file");
    return Status(StatusCode::kInvalidArgument);
  }
  duckdb_config config = nullptr;
  if (duckdb_create_config(&config) != DuckDBSuccess) {
    error->assign("cannot start DuckDB");
    return Status(StatusCode::kSourceError);
  }
  const bool ok = Set(config, "access_mode", "READ_ONLY", error) &&
                  Set(config, "enable_external_access", "false", error) &&
                  Set(config, "autoinstall_known_extensions", "false", error) &&
                  Set(config, "autoload_known_extensions", "false", error) &&
                  Set(config, "lock_configuration", "true", error);
  if (!ok) {
    duckdb_destroy_config(&config);
    return Status(StatusCode::kSourceError);
  }
  duckdb_database db = nullptr;
  char* open_error = nullptr;
  const duckdb_state os = duckdb_open_ext(file.c_str(), &db, config, &open_error);
  duckdb_destroy_config(&config);
  if (os != DuckDBSuccess) {
    error->assign(open_error != nullptr ? open_error : "cannot open");
    duckdb_free(open_error);
    return Status(StatusCode::kSourceError);
  }
  duckdb_connection conn = nullptr;
  if (duckdb_connect(db, &conn) != DuckDBSuccess) {
    duckdb_close(&db);
    error->assign("cannot connect to the DuckDB file");
    return Status(StatusCode::kSourceError);
  }
  return std::unique_ptr<Connection>(std::make_unique<DuckConnection>(db, conn));
}

}  // namespace fbmq::internal
