// Author: Ioannis Brant-Ioannidis

// fbmq: fast bare metal database reader.
//
// fbmq reads rows from a database and returns them as records: a timestamp
// plus key/value attributes, in columnar batches.
//
//   fbmq::Context ctx;
//   fbmq::SessionSpec spec;
//   spec.source = {.driver = "sqlite", .connection = "shop.db",
//                  .table = "orders", .time_column = "created_at",
//                  .cursor_column = "id"};
//   spec.filter = fbmq::Filter::AttrEquals("status", "failed");
//   auto session = fbmq::Session::Create(ctx, std::move(spec));
//   fbmq::Results r = (*session)->Read();
//   // r.cursor() is a token for the last id read ("i:41000"): store it
//   // and pass it as `after` next time to read only newer rows.
//
// A Session is immutable and thread-safe. Each Read opens its own
// connection, so reads may run at the same time.

#ifndef FBMQ_INCLUDE_FBMQ_FBMQ_H_
#define FBMQ_INCLUDE_FBMQ_FBMQ_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fbmq/export.h"
#include "fbmq/filter.h"
#include "fbmq/record.h"
#include "fbmq/status.h"

namespace fbmq {

inline constexpr int kVersionMajor = 4;
inline constexpr int kVersionMinor = 0;
inline constexpr int kVersionPatch = 0;

FBMQ_API std::string_view Version();

// The drivers this build has, for example {"duckdb", "mysql", "postgres",
// "sqlite", "sqlserver"}.
FBMQ_API std::vector<std::string> Drivers();

// ---------------------------------------------------------------------------
// Licensing
// ---------------------------------------------------------------------------

enum class LicenseState : uint8_t {
  kValid = 0,
  kExpiringSoon = 1,
  kGracePeriod = 2,
  kMissing = 3,
  kInvalidFormat = 4,
  kUnknownKey = 5,
  kInvalidSignature = 6,
  kWrongProduct = 7,
  kUnsupportedVersion = 8,
  kRevoked = 9,
  kClockSkew = 10,
  kNotYetValid = 11,
  kExpired = 12,
};

struct LicenseInfo {
  LicenseState state = LicenseState::kMissing;
  bool usable = false;
  bool in_grace = false;
  bool expiring_soon = false;
  int64_t expires_at = 0;     // UTC epoch seconds; 0 = perpetual.
  int64_t grace_ends_at = 0;  // UTC epoch seconds; 0 = none/perpetual.
  int max_major = 0;
  std::string customer;
  std::string license_id;
  Status status;
};

FBMQ_API LicenseInfo VerifyLicense(std::string_view token);

// ---------------------------------------------------------------------------
// Context
// ---------------------------------------------------------------------------

struct ContextOptions {
  // Optional explicit license file path or raw FBM1 token text. When both
  // are empty, fbmq checks FBMQ_LICENSE, FBMQ_LICENSE_FILE, and standard
  // paths.
  std::string license_path;
  std::string license_text;
};

// Verifies the license once. Create one and reuse it. Thread-safe.
class FBMQ_API Context {
 public:
  explicit Context(ContextOptions options = {});
  ~Context();
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;

  LicenseInfo license_info() const;
  Status license_status() const;

  struct Impl;
  Impl* impl() const { return impl_.get(); }

 private:
  std::unique_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------
// Sessions
// ---------------------------------------------------------------------------

// What the raw text of a record is.
enum class RawText : uint8_t {
  // The row's columns as one JSON object, in column order:
  // {"id":7,"status":"failed","note":null}. Numbers are JSON numbers,
  // text is a JSON string, binary values are hex strings.
  kJson,
  // No raw text. A filter, tag or probe that reads the raw text is refused.
  kNone,
};

// The unit of a time column stored as a number.
enum class TimeUnit : uint8_t { kSeconds, kMilliseconds, kMicroseconds,
                                kNanoseconds };

// Where the rows come from.
struct SourceSpec {
  // The driver: "duckdb", "mysql" (MySQL and MariaDB), "postgres",
  // "sqlite" or "sqlserver".
  std::string driver;
  // How to reach the database.
  //   sqlite: the path of the database file. It is opened read-only.
  //   postgres: a libpq connection string ("host=db dbname=shop
  //     user=reader" or "postgresql://reader@db/shop"). Every read runs in
  //     a read-only transaction. It must set host (or hostaddr), and may
  //     not set service, servicefile or passfile: libpq reads no
  //     ~/.pgpass and no service file. libpq still fills other settings
  //     it leaves out from the PG* environment variables.
  //   duckdb: the path of the database file. It is opened read-only, with
  //     no access to other files or URLs.
  //   mysql: "host=db port=3306 user=reader password=... database=shop".
  //     Every read runs in a read-only transaction.
  //   sqlserver: ODBC settings without a driver
  //     ("Server=db,1433;Database=shop;UID=reader;PWD=..."). SQL Server
  //     cannot refuse writes: use a read-only login.
  std::string connection;

  // Exactly one of `table` and `query`.
  // A table name; dots separate a schema from the table ("main.orders").
  // fbmq quotes every part, so a name is never read as SQL.
  std::string table;
  // With `table`: the columns to read, in order. Empty: every column.
  std::vector<std::string> columns;
  // One read-only SELECT (or WITH ... SELECT) statement. fbmq refuses
  // anything that writes and anything after the first statement, except
  // with sqlserver, where the login must be read-only (and a query may not
  // start with WITH).
  std::string query;

  // A column holding the row's time. Empty: records have no time.
  std::string time_column;
  // For a time column stored as a number.
  TimeUnit time_unit = TimeUnit::kSeconds;
  // For times written without a zone: minutes east of UTC.
  int time_offset_minutes = 0;

  // A column that only grows, such as an id. With it, every read is in its
  // order and Results::cursor() is a token for the last value read, so the
  // next read can start after it. Rows where it is NULL are never read.
  // Use unique values: rows that share the last value and arrive later are
  // not read.
  std::string cursor_column;
};

// The most match tags a session takes (bits 1-63 of a tag mask).
inline constexpr size_t kMaxTags = 63;
// The most probes an explain session takes.
inline constexpr size_t kMaxProbes = 4096;

struct SessionSpec {
  SourceSpec source;
  // Rows that pass are kept. All() keeps every row.
  Filter filter;
  // Match tags: more filters tested on every row next to `filter`. A row is
  // kept when the filter or any tag passes; its tag mask says which.
  std::vector<Filter> tags;
  // Explain sessions: every row is kept, and each row says which probes
  // it passed. For tools that explain why rows were or were not kept.
  std::vector<Filter> probes;
  RawText raw = RawText::kJson;
};

// What to read.
struct ReadRequest {
  // Read only rows whose cursor column is greater than this cursor: a
  // token from Results::cursor(), passed back as it is (needs
  // SourceSpec::cursor_column). Anything else is kInvalidArgument. Empty:
  // from the start.
  std::optional<std::string> after;
  // Read at most this many rows (before filtering). 0: no limit.
  uint64_t max_rows = 0;
  // Copied into every batch as its input index.
  uint32_t input_index = 0;
};

// Same values as the other fbm libraries.
enum class Action : uint8_t {
  kContinue,
  kStopAll = 3,  // Stop the read.
};

// Called with each batch of kept records, in row order. The batch is valid
// during the call only.
using BatchCallback = std::function<Action(const RecordBatch& batch)>;

// The outcome of one read.
class FBMQ_API Results {
 public:
  // Not OK when the read failed: a bad session, no license, or the
  // database refused (kSourceError; see error()).
  const Status& status() const { return status_; }
  bool ok() const { return status_.ok(); }
  // The database's message for kSourceError, else "".
  const std::string& error() const { return error_; }

  // Rows read from the database.
  uint64_t rows_seen() const { return seen_; }
  // Rows that passed the filter.
  uint64_t rows_matched() const { return matched_; }
  // Rows kept only because a match tag passed (not in rows_matched).
  uint64_t rows_tagged() const { return tagged_; }
  // Rows whose time column could not be read; they are kept without a time.
  uint64_t bad_times() const { return bad_times_; }
  // A token for the cursor column's value in the last row read, filtered
  // or not: "<kind>:<value>", where kind is i (integer), r (real or
  // numeric, every digit kept) or t (text). Store it as an opaque string.
  // Empty without a cursor column, when no row was read, and after an
  // error (rows since the last delivered batch were not delivered).
  const std::optional<std::string>& cursor() const { return cursor_; }

  // The kept records (empty in callback mode).
  const std::vector<RecordBatch>& batches() const { return batches_; }
  size_t record_count() const;

 private:
  friend class ResultsAccess;
  Status status_;
  std::string error_;
  uint64_t seen_ = 0, matched_ = 0, tagged_ = 0, bad_times_ = 0;
  std::optional<std::string> cursor_;
  std::vector<RecordBatch> batches_;
};

class FBMQ_API Session {
 public:
  // Checks the spec and compiles the filters. Does not connect.
  static Result<std::unique_ptr<Session>> Create(const Context& ctx,
                                                 SessionSpec spec);
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  // Reads and collects every kept record.
  Results Read(const ReadRequest& request = {}) const;
  // Reads and hands each batch to `on_batch`; Results then has counters
  // and the cursor only.
  Results Read(const ReadRequest& request, const BatchCallback& on_batch) const;

  // The SQL a read with `request` sends (for logs and tests). Holds
  // placeholders, never the cursor value.
  std::string Sql(const ReadRequest& request = {}) const;

  struct Impl;

 private:
  explicit Session(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace fbmq

#endif  // FBMQ_INCLUDE_FBMQ_FBMQ_H_
