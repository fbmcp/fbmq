// Author: Ioannis Brant-Ioannidis

#include "fbmq/fbmq_c.h"

#include <cstddef>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "tests/test_db.h"

extern "C" int fbmq_capi_smoke(void);

namespace fbmq {
namespace {

// The batch view has the same layout as the other fbm libraries' views, so
// a caller can read either with one struct. These are the offsets on a
// 64-bit target.
static_assert(sizeof(void*) != 8 || offsetof(fbmq_batch_view, count) == 0);
static_assert(sizeof(void*) != 8 ||
              offsetof(fbmq_batch_view, input_index) == 8);
static_assert(sizeof(void*) != 8 ||
              offsetof(fbmq_batch_view, timestamps_ns) == 16);
static_assert(sizeof(void*) != 8 ||
              offsetof(fbmq_batch_view, attribute_total) == 88);
static_assert(sizeof(void*) != 8 || offsetof(fbmq_batch_view, heap) == 104);
static_assert(sizeof(void*) != 8 || sizeof(fbmq_batch_view) == 112);

TEST(CapiTest, ReadsThroughTheCApi) {
  TestDb db("capi",
            "CREATE TABLE t (id INTEGER, level TEXT);"
            "INSERT INTO t VALUES (1, 'INFO'), (2, 'WARN'), (3, 'WARN');");
  fbmq_context* ctx = fbmq_context_create_with(nullptr);
  ASSERT_NE(ctx, nullptr);
  fbmq_source src;
  fbmq_source_init(&src);
  src.driver = "sqlite";
  src.connection = db.path().c_str();
  src.table = "t";
  src.cursor_column = "id";
  fbmq_filter* f = fbmq_filter_attribute("level", 1, "warn", 4, 1);
  fbmq_filter* tag = fbmq_filter_attribute("id", 1, "1", 1, 0);
  const fbmq_filter* tags[] = {tag};
  fbmq_session* s = nullptr;
  ASSERT_EQ(fbmq_session_create(ctx, &src, f, tags, 1, nullptr, 0,
                                FBMQ_RAW_JSON, &s),
            FBMQ_OK);

  fbmq_read_request req;
  fbmq_read_request_init(&req);
  req.after = "i:1";
  req.after_size = 3;
  req.has_after = 1;
  char sql[256];
  const size_t n = fbmq_session_sql(s, &req, sql, sizeof(sql));
  EXPECT_EQ(std::string(sql, n),
            "SELECT * FROM \"t\" WHERE \"id\" > ?1 ORDER BY \"id\"");

  fbmq_read_request_init(&req);
  fbmq_results* r = fbmq_session_read(s, &req);
  ASSERT_EQ(fbmq_results_status(r), FBMQ_OK);
  EXPECT_EQ(fbmq_results_rows_seen(r), 3u);
  EXPECT_EQ(fbmq_results_rows_matched(r), 2u);
  EXPECT_EQ(fbmq_results_rows_tagged(r), 1u);
  fbmq_str cursor;
  ASSERT_EQ(fbmq_results_cursor(r, &cursor), 1);
  EXPECT_EQ(std::string(cursor.data, cursor.size), "i:3");
  ASSERT_EQ(fbmq_results_batch_count(r), 1u);
  fbmq_batch_view v;
  ASSERT_EQ(fbmq_results_batch(r, 0, &v), FBMQ_OK);
  ASSERT_EQ(v.count, 3u);
  EXPECT_EQ(v.base, nullptr);
  const fbmq_attr_span& a = v.attributes[v.attr_begin[1] + 1];
  EXPECT_EQ(std::string(v.heap + (a.key.offset & 0x7fffffffu), a.key.length),
            "level");
  EXPECT_EQ(
      std::string(v.heap + (a.value.offset & 0x7fffffffu), a.value.length),
      "WARN");
  const fbmq_span raw = v.raw[2];
  EXPECT_EQ(std::string(v.heap + (raw.offset & 0x7fffffffu), raw.length),
            R"({"id":3,"level":"WARN"})");
  const uint64_t* masks = fbmq_results_batch_tags(r, 0);
  ASSERT_NE(masks, nullptr);
  EXPECT_EQ(masks[0], 2u);
  EXPECT_EQ(masks[1], 1u);
  fbmq_results_destroy(r);

  struct Seen {
    size_t rows = 0;
  } seen;
  r = fbmq_session_read_each(
      s, nullptr,
      [](void* user, const fbmq_batch_view* view, const uint64_t*,
         const uint64_t*, size_t) {
        static_cast<Seen*>(user)->rows += view->count;
        return FBMQ_CONTINUE;
      },
      &seen);
  EXPECT_EQ(fbmq_results_status(r), FBMQ_OK);
  EXPECT_EQ(seen.rows, 3u);
  EXPECT_EQ(fbmq_results_batch_count(r), 0u);
  fbmq_results_destroy(r);

  fbmq_session_destroy(s);
  fbmq_filter_destroy(tag);
  fbmq_filter_destroy(f);
  fbmq_context_destroy(ctx);
}

TEST(CapiTest, ReportsErrors) {
  fbmq_context* ctx = fbmq_context_create_with(nullptr);
  fbmq_source src;
  fbmq_source_init(&src);
  src.driver = "sqlite";
  src.connection = "/nonexistent/db.sqlite";
  src.table = "t";
  fbmq_session* s = nullptr;
  ASSERT_EQ(fbmq_session_create(ctx, &src, nullptr, nullptr, 0, nullptr, 0,
                                FBMQ_RAW_JSON, &s),
            FBMQ_OK);
  fbmq_results* r = fbmq_session_read(s, nullptr);
  EXPECT_EQ(fbmq_results_status(r), FBMQ_SOURCE_ERROR);
  EXPECT_GT(fbmq_results_error(r).size, 0u);
  EXPECT_STREQ(fbmq_status_name(FBMQ_SOURCE_ERROR), "SourceError");
  fbmq_results_destroy(r);
  fbmq_session_destroy(s);

  src.driver = "nosuch";
  EXPECT_EQ(fbmq_session_create(ctx, &src, nullptr, nullptr, 0, nullptr, 0,
                                FBMQ_RAW_JSON, &s),
            FBMQ_NOT_FOUND);
  EXPECT_EQ(fbmq_has_driver("sqlite"), 1);
  EXPECT_EQ(fbmq_has_driver("nosuch"), 0);
  fbmq_context_destroy(ctx);
}

TEST(CapiTest, TheHeaderIsPlainC) { EXPECT_EQ(fbmq_capi_smoke(), 0); }

}  // namespace
}  // namespace fbmq
