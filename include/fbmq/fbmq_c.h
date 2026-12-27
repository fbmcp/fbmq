// Author: Ioannis Brant-Ioannidis

/* fbmq C API: a thin layer over the C++ API for C, C# and others.
 *
 *   fbmq_context* ctx = fbmq_context_create_with(NULL);
 *   fbmq_source src;
 *   fbmq_source_init(&src);
 *   src.driver = "sqlite"; src.connection = "shop.db"; src.table = "orders";
 *   src.cursor_column = "id";
 *   fbmq_filter* f = fbmq_filter_attribute("status", 1, "failed", 6, 0);
 *   fbmq_session* s = NULL;
 *   fbmq_session_create(ctx, &src, f, NULL, 0, NULL, 0, FBMQ_RAW_JSON, &s);
 *   fbmq_read_request req;
 *   fbmq_read_request_init(&req);
 *   fbmq_results* r = fbmq_session_read(s, &req);
 *   for (size_t b = 0; b < fbmq_results_batch_count(r); ++b) {
 *     fbmq_batch_view v;
 *     fbmq_results_batch(r, b, &v);   // columns, zero copy
 *   }
 *   fbmq_results_destroy(r); fbmq_session_destroy(s);
 *   fbmq_filter_destroy(f); fbmq_context_destroy(ctx);
 *
 * Strings are not NUL-terminated: use data and size. Text in results stays
 * valid until the results are destroyed. */

#ifndef FBMQ_INCLUDE_FBMQ_FBMQ_C_H_
#define FBMQ_INCLUDE_FBMQ_FBMQ_C_H_

#include <stddef.h>
#include <stdint.h>

#include "fbmq/export.h"
#include "fbmq/types_c.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct fbmq_context fbmq_context;
typedef struct fbmq_filter fbmq_filter;
typedef struct fbmq_session fbmq_session;
typedef struct fbmq_results fbmq_results;

/* Same values as fbmq::Action. */
typedef enum fbmq_action { FBMQ_CONTINUE = 0, FBMQ_STOP_ALL = 3 } fbmq_action;

/* Same values as fbmq::RawText. */
typedef enum fbmq_raw { FBMQ_RAW_JSON = 0, FBMQ_RAW_NONE = 1 } fbmq_raw;

/* Same values as fbmq::TimeUnit. */
typedef enum fbmq_time_unit {
  FBMQ_TIME_SECONDS = 0,
  FBMQ_TIME_MILLISECONDS,
  FBMQ_TIME_MICROSECONDS,
  FBMQ_TIME_NANOSECONDS
} fbmq_time_unit;

FBMQ_API const char* fbmq_version(void);
FBMQ_API const char* fbmq_status_name(fbmq_status status);
FBMQ_API int fbmq_attest(const uint8_t nonce[32], uint8_t out_mac[64]);
/* 1 when this build has the driver ("duckdb", "mysql", "postgres", "sqlite",
 * "sqlserver"). */
FBMQ_API int fbmq_has_driver(const char* name);

typedef struct fbmq_context_options {
  const char* license_path; /* Optional explicit license file path (UTF-8). */
  const char* license_text; /* Optional raw FBM1 token text (UTF-8). */
} fbmq_context_options;

typedef struct fbmq_license_info {
  uint32_t size;
  int32_t state;         /* fbmq_license_state */
  int32_t usable;        /* Non-zero when valid, expiring soon, or in grace. */
  int32_t in_grace;      /* Non-zero during grace period. */
  int32_t expiring_soon; /* Non-zero within warn_days of expiration. */
  int32_t status;        /* FBMQ_OK or FBMQ_LICENSE_*. */
  int32_t max_major;
  int64_t expires_at;    /* UTC epoch seconds; 0 = perpetual. */
  int64_t grace_ends_at; /* UTC epoch seconds; 0 = none/perpetual. */
  char customer[128];
  char license_id[64];
} fbmq_license_info;

FBMQ_API void fbmq_context_options_init(fbmq_context_options* options);
/* options may be NULL (all defaults). */
FBMQ_API fbmq_context* fbmq_context_create_with(
    const fbmq_context_options* options);
FBMQ_API fbmq_status fbmq_context_license_info(const fbmq_context* ctx,
                                               fbmq_license_info* out);
FBMQ_API fbmq_status fbmq_verify_license(const char* token,
                                         fbmq_license_info* out);
FBMQ_API void fbmq_context_destroy(fbmq_context* ctx);

/* Filters. Combinators copy their arguments; destroy every filter. */
FBMQ_API fbmq_filter* fbmq_filter_all(void);
FBMQ_API fbmq_filter* fbmq_filter_time_range(int64_t from_ns, int64_t to_ns);
FBMQ_API fbmq_filter* fbmq_filter_none(void);
/* text_op: 0 contains, 1 equals, 2 prefix, 3 exists. On the raw record. */
FBMQ_API fbmq_filter* fbmq_filter_text(int text_op, const char* value,
                                       size_t value_size, int case_insensitive);
/* The same on the value of the attribute `key` ("" if it is missing). */
FBMQ_API fbmq_filter* fbmq_filter_attribute(const char* key, int text_op,
                                            const char* value,
                                            size_t value_size,
                                            int case_insensitive);
/* key: an attribute, or NULL for the raw record. */
FBMQ_API fbmq_filter* fbmq_filter_regex(const char* key, const char* pattern,
                                        int case_insensitive);
FBMQ_API fbmq_filter* fbmq_filter_and(const fbmq_filter* a,
                                      const fbmq_filter* b);
FBMQ_API fbmq_filter* fbmq_filter_or(const fbmq_filter* a,
                                     const fbmq_filter* b);
FBMQ_API fbmq_filter* fbmq_filter_not(const fbmq_filter* a);
FBMQ_API void fbmq_filter_destroy(fbmq_filter* f);

/* Where the rows come from (fbmq::SourceSpec). NULL strings are empty. */
/* The fields of fbmq::SourceSpec; see fbmq.h for each. */
typedef struct fbmq_source {
  const char* driver;
  const char* connection;
  const char* table;
  const char* const* columns;
  size_t column_count;
  const char* query;
  const char* time_column;
  int time_unit; /* fbmq_time_unit */
  int time_offset_minutes;
  const char* cursor_column;
} fbmq_source;

FBMQ_API void fbmq_source_init(fbmq_source* source);

/* filter may be NULL (keep every row). tags: up to 63 match tags; probes:
 * up to 4096 (an explain session). raw: fbmq_raw. */
FBMQ_API fbmq_status
fbmq_session_create(const fbmq_context* ctx, const fbmq_source* source,
                    const fbmq_filter* filter, const fbmq_filter* const* tags,
                    size_t tag_count, const fbmq_filter* const* probes,
                    size_t probe_count, int raw, fbmq_session** out);
FBMQ_API void fbmq_session_destroy(fbmq_session* s);

typedef struct fbmq_read_request {
  const char* after; /* A cursor token from fbmq_results_cursor, as it is;
                        used when has_after is non-zero. */
  size_t after_size;
  int has_after;
  uint64_t max_rows; /* 0: no limit. */
  uint32_t input_index;
} fbmq_read_request;

FBMQ_API void fbmq_read_request_init(fbmq_read_request* request);

/* The SQL the read sends, NUL-terminated, into buf (at most cap bytes).
 * Returns the size it needs, without the NUL. */
FBMQ_API size_t fbmq_session_sql(const fbmq_session* s,
                                 const fbmq_read_request* request, char* buf,
                                 size_t cap);

/* Zero-copy columnar batch view: the same layout as the other fbm
 * libraries' batch views. */
typedef struct fbmq_span {
  uint32_t offset; /* bit 31 set: offset in heap; clear: offset in base */
  uint32_t length;
} fbmq_span;

typedef struct fbmq_attr_span {
  fbmq_span key;
  fbmq_span value;
} fbmq_attr_span;

typedef struct fbmq_batch_view {
  size_t count; /* <= 4096 */
  uint32_t input_index;
  const int64_t* timestamps_ns;     /* [count] */
  const uint16_t* time_flags;       /* [count] */
  const uint8_t* record_flags;      /* [count] */
  const fbmq_span* raw;             /* [count] */
  const uint64_t* byte_offsets;     /* [count] */
  const uint64_t* line_numbers;     /* [count] */
  const uint32_t* attr_begin;       /* [count] */
  const uint32_t* attr_count;       /* [count] */
  const fbmq_attr_span* attributes; /* [attribute_total] */
  size_t attribute_total;
  const char* base; /* always NULL: rows own all their text */
  const char* heap; /* owned span buffer */
} fbmq_batch_view;

/* Called with each batch of kept records, in row order; the view and the
 * arrays are valid during the call only. tags: one mask per record, or NULL
 * without tags. probes: probe_words words per record, or NULL. */
typedef fbmq_action (*fbmq_batch_fn)(void* user, const fbmq_batch_view* view,
                                     const uint64_t* tags,
                                     const uint64_t* probes,
                                     size_t probe_words);

/* Reads and collects. request may be NULL (read everything). Never NULL
 * except out of memory; check fbmq_results_status. */
FBMQ_API fbmq_results* fbmq_session_read(const fbmq_session* s,
                                         const fbmq_read_request* request);
/* Reads and hands each batch to fn; the results then hold counters and the
 * cursor only. */
FBMQ_API fbmq_results* fbmq_session_read_each(const fbmq_session* s,
                                              const fbmq_read_request* request,
                                              fbmq_batch_fn fn, void* user);

FBMQ_API fbmq_status fbmq_results_status(const fbmq_results* r);
/* The database's message for FBMQ_SOURCE_ERROR, else empty. */
FBMQ_API fbmq_str fbmq_results_error(const fbmq_results* r);
FBMQ_API uint64_t fbmq_results_rows_seen(const fbmq_results* r);
FBMQ_API uint64_t fbmq_results_rows_matched(const fbmq_results* r);
FBMQ_API uint64_t fbmq_results_rows_tagged(const fbmq_results* r);
FBMQ_API uint64_t fbmq_results_bad_times(const fbmq_results* r);
/* 1 and *out set to the cursor token ("i:42") when the read has one,
 * else 0 (no cursor column, no rows, or an error). Store it as an opaque
 * string and pass it back as fbmq_read_request.after. */
FBMQ_API int fbmq_results_cursor(const fbmq_results* r, fbmq_str* out);
FBMQ_API size_t fbmq_results_batch_count(const fbmq_results* r);
FBMQ_API fbmq_status fbmq_results_batch(const fbmq_results* r,
                                        size_t batch_index,
                                        fbmq_batch_view* out);
/* The tag masks of a batch ([count] of its view), or NULL without tags. */
FBMQ_API const uint64_t* fbmq_results_batch_tags(const fbmq_results* r,
                                                 size_t batch_index);
/* Explain sessions: the probe bits of a batch, *words per record. NULL and
 * *words = 0 otherwise. */
FBMQ_API const uint64_t* fbmq_results_batch_probes(const fbmq_results* r,
                                                   size_t batch_index,
                                                   size_t* words);
FBMQ_API void fbmq_results_destroy(fbmq_results* r);

#ifdef __cplusplus
}
#endif

#endif /* FBMQ_INCLUDE_FBMQ_FBMQ_C_H_ */
