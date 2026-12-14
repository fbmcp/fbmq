// Author: Ioannis Brant-Ioannidis

// The C API over the C++ API.

#include "fbmq/fbmq_c.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "fbmq/fbmq.h"
#include "src/license/license.h"

static_assert(sizeof(fbmq_span) == sizeof(fbmq::Span));
static_assert(offsetof(fbmq_span, offset) == offsetof(fbmq::Span, offset));
static_assert(offsetof(fbmq_span, length) == offsetof(fbmq::Span, length));
static_assert(sizeof(fbmq_attr_span) == sizeof(fbmq::AttrSpan));
static_assert(offsetof(fbmq_attr_span, key) == offsetof(fbmq::AttrSpan, key));
static_assert(offsetof(fbmq_attr_span, value) ==
              offsetof(fbmq::AttrSpan, value));
static_assert(FBMQ_SOURCE_ERROR ==
              static_cast<int>(fbmq::StatusCode::kSourceError));
static_assert(FBMQ_LICENSE_STATE_EXPIRED ==
              static_cast<int>(fbmq::LicenseState::kExpired));
static_assert(FBMQ_RAW_NONE == static_cast<int>(fbmq::RawText::kNone));
static_assert(FBMQ_TIME_NANOSECONDS ==
              static_cast<int>(fbmq::TimeUnit::kNanoseconds));
static_assert(FBMQ_STOP_ALL == static_cast<int>(fbmq::Action::kStopAll));

struct fbmq_context {
  fbmq::Context ctx;
  explicit fbmq_context(const fbmq::ContextOptions& options) : ctx(options) {}
};

struct fbmq_filter {
  fbmq::Filter f;
};

struct fbmq_session {
  std::unique_ptr<fbmq::Session> s;
};

struct fbmq_results {
  fbmq::Results r;
};

namespace {

fbmq_status ToC(const fbmq::Status& s) {
  return static_cast<fbmq_status>(s.code());
}

void CopyCString(char* dst, size_t dst_size, std::string_view src) {
  if (dst_size == 0) return;
  const size_t n = std::min(src.size(), dst_size - 1);
  if (n > 0) std::memcpy(dst, src.data(), n);
  dst[n] = '\0';
}

void ToCLicenseInfo(const fbmq::LicenseInfo& info, fbmq_license_info& c) {
  c.state = static_cast<int32_t>(info.state);
  c.usable = info.usable ? 1 : 0;
  c.in_grace = info.in_grace ? 1 : 0;
  c.expiring_soon = info.expiring_soon ? 1 : 0;
  c.status = ToC(info.status);
  c.max_major = info.max_major;
  c.expires_at = info.expires_at;
  c.grace_ends_at = info.grace_ends_at;
  CopyCString(c.customer, sizeof(c.customer), info.customer);
  CopyCString(c.license_id, sizeof(c.license_id), info.license_id);
}

std::string Text(const char* s) { return s != nullptr ? s : ""; }

fbmq::FieldRef Where(const char* key) {
  return key == nullptr ? fbmq::FieldRef::Raw() : fbmq::FieldRef::Attr(key);
}

fbmq::Case CaseOf(int ci) {
  return ci != 0 ? fbmq::Case::kInsensitive : fbmq::Case::kSensitive;
}

fbmq_filter* Wrap(fbmq::Filter f) {
  return new (std::nothrow) fbmq_filter{std::move(f)};
}

fbmq::ReadRequest ToRequest(const fbmq_read_request* r) {
  fbmq::ReadRequest req;
  if (r == nullptr) return req;
  if (r->has_after != 0) {
    req.after = r->after != nullptr ? std::string(r->after, r->after_size)
                                    : std::string();
  }
  req.max_rows = r->max_rows;
  req.input_index = r->input_index;
  return req;
}

void ToView(const fbmq::RecordBatch& b, fbmq_batch_view* v) {
  v->count = b.size();
  v->input_index = b.input_index();
  v->timestamps_ns = b.timestamps_data();
  v->time_flags = b.time_flags_data();
  v->record_flags = b.flags_data();
  v->raw = reinterpret_cast<const fbmq_span*>(b.raw_data());
  v->byte_offsets = b.byte_offsets_data();
  v->line_numbers = b.line_numbers_data();
  v->attr_begin = b.attr_begin_data();
  v->attr_count = b.attr_count_data();
  v->attributes = reinterpret_cast<const fbmq_attr_span*>(b.attrs_data());
  v->attribute_total = b.attribute_total();
  v->base = nullptr;
  v->heap = b.heap_data();
}

}  // namespace

extern "C" {

const char* fbmq_version(void) { return "4.0.0"; }

int fbmq_attest(const uint8_t nonce[32], uint8_t out_mac[64]) {
  return fbmq::license::Attest(fbmq_version(), nonce, out_mac)
             ? FBMQ_OK
             : FBMQ_INVALID_ARGUMENT;
}

const char* fbmq_status_name(fbmq_status status) {
  static const char* const kNames[] = {"Ok",
                                       "InvalidArgument",
                                       "NotFound",
                                       "OutOfMemory",
                                       "Io",
                                       "Truncated",
                                       "Corrupt",
                                       "ChecksumMismatch",
                                       "Unsupported",
                                       "LimitExceeded",
                                       "Cancelled",
                                       "Aborted",
                                       "DecoderFailed",
                                       "LicenseMissing",
                                       "LicenseInvalid",
                                       "LicenseExpired",
                                       "SourceError"};
  const unsigned i = static_cast<unsigned>(status);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "Unknown";
}

int fbmq_has_driver(const char* name) {
  if (name == nullptr) return 0;
  for (const std::string& d : fbmq::Drivers()) {
    if (d == name) return 1;
  }
  return 0;
}

void fbmq_context_options_init(fbmq_context_options* o) {
  *o = fbmq_context_options{};
}

fbmq_context* fbmq_context_create_with(const fbmq_context_options* options) {
  fbmq::ContextOptions o;
  if (options != nullptr) {
    o.license_path = Text(options->license_path);
    o.license_text = Text(options->license_text);
  }
  return new (std::nothrow) fbmq_context(o);
}

fbmq_status fbmq_context_license_info(const fbmq_context* ctx,
                                      fbmq_license_info* out) {
  if (ctx == nullptr || out == nullptr) return FBMQ_INVALID_ARGUMENT;
  fbmq_license_info c = {};
  const size_t n = std::min<size_t>(out->size, sizeof(c));
  c.size = out->size;
  ToCLicenseInfo(ctx->ctx.license_info(), c);
  std::memcpy(out, &c, n);
  return FBMQ_OK;
}

fbmq_status fbmq_verify_license(const char* token, fbmq_license_info* out) {
  if (out == nullptr) return FBMQ_INVALID_ARGUMENT;
  fbmq_license_info c = {};
  const size_t n = std::min<size_t>(out->size, sizeof(c));
  c.size = out->size;
  ToCLicenseInfo(fbmq::VerifyLicense(token != nullptr ? std::string_view(token)
                                                      : std::string_view()),
                 c);
  std::memcpy(out, &c, n);
  return FBMQ_OK;
}

void fbmq_context_destroy(fbmq_context* ctx) { delete ctx; }

fbmq_filter* fbmq_filter_all(void) { return Wrap(fbmq::Filter::All()); }

fbmq_filter* fbmq_filter_time_range(int64_t from_ns, int64_t to_ns) {
  return Wrap(fbmq::Filter::TimeRange(from_ns, to_ns));
}

fbmq_filter* fbmq_filter_none(void) { return Wrap(fbmq::Filter::None()); }

fbmq_filter* fbmq_filter_text(int text_op, const char* value, size_t value_size,
                              int case_insensitive) {
  if (text_op < 0 || text_op > 3) return nullptr;
  return Wrap(fbmq::Filter::Text(
      fbmq::FieldRef::Raw(), static_cast<fbmq::TextOp>(text_op),
      std::string_view(value, value_size), CaseOf(case_insensitive)));
}

fbmq_filter* fbmq_filter_attribute(const char* key, int text_op,
                                   const char* value, size_t value_size,
                                   int case_insensitive) {
  if (key == nullptr || text_op < 0 || text_op > 3) return nullptr;
  return Wrap(fbmq::Filter::Text(
      fbmq::FieldRef::Attr(key), static_cast<fbmq::TextOp>(text_op),
      std::string_view(value, value_size), CaseOf(case_insensitive)));
}

fbmq_filter* fbmq_filter_regex(const char* key, const char* pattern,
                               int case_insensitive) {
  if (pattern == nullptr) return nullptr;
  return Wrap(
      fbmq::Filter::Regex(pattern, Where(key), CaseOf(case_insensitive)));
}

fbmq_filter* fbmq_filter_and(const fbmq_filter* a, const fbmq_filter* b) {
  if (a == nullptr || b == nullptr) return nullptr;
  return Wrap(a->f && b->f);
}

fbmq_filter* fbmq_filter_or(const fbmq_filter* a, const fbmq_filter* b) {
  if (a == nullptr || b == nullptr) return nullptr;
  return Wrap(a->f || b->f);
}

fbmq_filter* fbmq_filter_not(const fbmq_filter* a) {
  if (a == nullptr) return nullptr;
  return Wrap(!a->f);
}

void fbmq_filter_destroy(fbmq_filter* f) { delete f; }

void fbmq_source_init(fbmq_source* source) { *source = fbmq_source{}; }

fbmq_status fbmq_session_create(const fbmq_context* ctx,
                                const fbmq_source* source,
                                const fbmq_filter* filter,
                                const fbmq_filter* const* tags,
                                size_t tag_count,
                                const fbmq_filter* const* probes,
                                size_t probe_count, int raw,
                                fbmq_session** out) {
  if (ctx == nullptr || source == nullptr || out == nullptr ||
      (tag_count != 0 && tags == nullptr) ||
      (probe_count != 0 && probes == nullptr) ||
      (source->column_count != 0 && source->columns == nullptr) ||
      raw < FBMQ_RAW_JSON || raw > FBMQ_RAW_NONE ||
      source->time_unit < FBMQ_TIME_SECONDS ||
      source->time_unit > FBMQ_TIME_NANOSECONDS) {
    return FBMQ_INVALID_ARGUMENT;
  }
  *out = nullptr;
  fbmq::SessionSpec spec;
  fbmq::SourceSpec& s = spec.source;
  s.driver = Text(source->driver);
  s.connection = Text(source->connection);
  s.table = Text(source->table);
  for (size_t i = 0; i < source->column_count; ++i) {
    if (source->columns[i] == nullptr) return FBMQ_INVALID_ARGUMENT;
    s.columns.emplace_back(source->columns[i]);
  }
  s.query = Text(source->query);
  s.time_column = Text(source->time_column);
  s.time_unit = static_cast<fbmq::TimeUnit>(source->time_unit);
  s.time_offset_minutes = source->time_offset_minutes;
  s.cursor_column = Text(source->cursor_column);
  if (filter != nullptr) spec.filter = filter->f;
  for (size_t i = 0; i < tag_count; ++i) {
    if (tags[i] == nullptr) return FBMQ_INVALID_ARGUMENT;
    spec.tags.push_back(tags[i]->f);
  }
  for (size_t i = 0; i < probe_count; ++i) {
    if (probes[i] == nullptr) return FBMQ_INVALID_ARGUMENT;
    spec.probes.push_back(probes[i]->f);
  }
  spec.raw = static_cast<fbmq::RawText>(raw);
  fbmq::Result<std::unique_ptr<fbmq::Session>> session =
      fbmq::Session::Create(ctx->ctx, std::move(spec));
  if (!session.ok()) return ToC(session.status());
  *out = new (std::nothrow) fbmq_session{std::move(*session)};
  return *out != nullptr ? FBMQ_OK : FBMQ_OUT_OF_MEMORY;
}

void fbmq_session_destroy(fbmq_session* s) { delete s; }

void fbmq_read_request_init(fbmq_read_request* request) {
  *request = fbmq_read_request{};
}

size_t fbmq_session_sql(const fbmq_session* s,
                        const fbmq_read_request* request, char* buf,
                        size_t cap) {
  if (s == nullptr) return 0;
  const std::string sql = s->s->Sql(ToRequest(request));
  CopyCString(buf, buf != nullptr ? cap : 0, sql);
  return sql.size();
}

fbmq_results* fbmq_session_read(const fbmq_session* s,
                                const fbmq_read_request* request) {
  if (s == nullptr) return nullptr;
  return new (std::nothrow) fbmq_results{s->s->Read(ToRequest(request))};
}

fbmq_results* fbmq_session_read_each(const fbmq_session* s,
                                     const fbmq_read_request* request,
                                     fbmq_batch_fn fn, void* user) {
  if (s == nullptr || fn == nullptr) return nullptr;
  fbmq::Results r = s->s->Read(
      ToRequest(request), [fn, user](const fbmq::RecordBatch& b) {
        fbmq_batch_view v;
        ToView(b, &v);
        const auto tags = b.tag_masks();
        const auto probes = b.probes();
        return static_cast<fbmq::Action>(
            fn(user, &v, tags.empty() ? nullptr : tags.data(),
               probes.empty() ? nullptr : probes.data(), b.probe_words()));
      });
  return new (std::nothrow) fbmq_results{std::move(r)};
}

fbmq_status fbmq_results_status(const fbmq_results* r) {
  return r != nullptr ? ToC(r->r.status()) : FBMQ_INVALID_ARGUMENT;
}

fbmq_str fbmq_results_error(const fbmq_results* r) {
  if (r == nullptr) return fbmq_str{nullptr, 0};
  return fbmq_str{r->r.error().data(), r->r.error().size()};
}

uint64_t fbmq_results_rows_seen(const fbmq_results* r) {
  return r != nullptr ? r->r.rows_seen() : 0;
}
uint64_t fbmq_results_rows_matched(const fbmq_results* r) {
  return r != nullptr ? r->r.rows_matched() : 0;
}
uint64_t fbmq_results_rows_tagged(const fbmq_results* r) {
  return r != nullptr ? r->r.rows_tagged() : 0;
}
uint64_t fbmq_results_bad_times(const fbmq_results* r) {
  return r != nullptr ? r->r.bad_times() : 0;
}

int fbmq_results_cursor(const fbmq_results* r, fbmq_str* out) {
  if (r == nullptr || out == nullptr || !r->r.cursor().has_value()) return 0;
  const std::string& c = *r->r.cursor();
  *out = fbmq_str{c.data(), c.size()};
  return 1;
}

size_t fbmq_results_batch_count(const fbmq_results* r) {
  return r != nullptr ? r->r.batches().size() : 0;
}

fbmq_status fbmq_results_batch(const fbmq_results* r, size_t batch_index,
                               fbmq_batch_view* out) {
  if (r == nullptr || out == nullptr ||
      batch_index >= r->r.batches().size()) {
    return FBMQ_INVALID_ARGUMENT;
  }
  ToView(r->r.batches()[batch_index], out);
  return FBMQ_OK;
}

const uint64_t* fbmq_results_batch_tags(const fbmq_results* r,
                                        size_t batch_index) {
  if (r == nullptr || batch_index >= r->r.batches().size()) return nullptr;
  const auto tags = r->r.batches()[batch_index].tag_masks();
  return tags.empty() ? nullptr : tags.data();
}

const uint64_t* fbmq_results_batch_probes(const fbmq_results* r,
                                          size_t batch_index, size_t* words) {
  if (words != nullptr) *words = 0;
  if (r == nullptr || words == nullptr ||
      batch_index >= r->r.batches().size()) {
    return nullptr;
  }
  const fbmq::RecordBatch& b = r->r.batches()[batch_index];
  if (b.probes().empty()) return nullptr;
  *words = b.probe_words();
  return b.probes().data();
}

void fbmq_results_destroy(fbmq_results* r) { delete r; }

}  // extern "C"
