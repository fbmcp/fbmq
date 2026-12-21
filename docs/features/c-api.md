# The C API

`include/fbmq/fbmq_c.h` is a plain C11 header over the C++ API (`src/capi/fbmq_c.cc`).
Every object the API creates has a matching `_destroy`. Every function that can fail returns an `fbmq_status`, or results whose status says what happened.

```c
fbmq_context* ctx = fbmq_context_create_with(NULL);   /* license from FBMQ_LICENSE, ... */
fbmq_source src;
fbmq_source_init(&src);
src.driver = "sqlite";
src.connection = "shop.db";
src.table = "orders";
src.cursor_column = "id";
fbmq_filter* f = fbmq_filter_attribute("status", 1 /* equals */, "failed", 6, 0);
fbmq_session* s = NULL;
fbmq_session_create(ctx, &src, f, NULL, 0, NULL, 0, FBMQ_RAW_JSON, &s);

fbmq_read_request req;
fbmq_read_request_init(&req);          /* no cursor: read from the start */
fbmq_results* r = fbmq_session_read(s, &req);
for (size_t b = 0; b < fbmq_results_batch_count(r); ++b) {
  fbmq_batch_view v;
  fbmq_results_batch(r, b, &v);        /* columns, zero copy */
}
fbmq_str cursor;
if (fbmq_results_status(r) == FBMQ_OK && fbmq_results_cursor(r, &cursor)) {
  /* store the token cursor.data / cursor.size as it is; pass it as
     req.after next time */
}
fbmq_results_destroy(r);
fbmq_session_destroy(s);
fbmq_filter_destroy(f);
fbmq_context_destroy(ctx);
```

## Parts

| Group | Functions |
|---|---|
| Library | `fbmq_version`, `fbmq_status_name`, `fbmq_has_driver` (`"duckdb"`, `"mysql"`, `"postgres"`, `"sqlite"`, `"sqlserver"`), `fbmq_attest`. |
| Context and license | `fbmq_context_options_init`, `fbmq_context_create_with`, `fbmq_context_license_info`, `fbmq_verify_license`, `fbmq_context_destroy`. |
| Filters | `fbmq_filter_all`, `_none`, `_time_range`, `_text`, `_attribute`, `_regex`, `_and`, `_or`, `_not`, `_destroy`. The same signatures as the other fbm readers. Combinators copy their arguments. |
| Session | `fbmq_source_init`, `fbmq_session_create` (filter, up to 63 tags, up to 4096 probes, raw mode), `fbmq_session_sql`, `fbmq_session_destroy`. |
| Reading | `fbmq_read_request_init`, `fbmq_session_read` (collects batches), `fbmq_session_read_each` (a callback per batch, which can return `FBMQ_STOP_ALL`). |
| Results | `fbmq_results_status`, `_error`, `_rows_seen`, `_rows_matched`, `_rows_tagged`, `_bad_times`, `_cursor`, `_batch_count`, `_batch`, `_batch_tags`, `_batch_probes`, `_destroy`. |

## The batch view

`fbmq_batch_view` has the same fields, in the same order, as the batch views of the other fbm readers, so one reader of batches works for all of them.
Text is an `fbmq_span`: bit 31 of `offset` set means the heap. fbmq always sets it, and `base` is always NULL, because a batch owns all its text.
`tests/capi_test.cc` checks the field offsets on 64-bit targets, and `tests/capi_smoke.c` compiles the header as C.
