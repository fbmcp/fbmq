// Author: Ioannis Brant-Ioannidis

// Filters, match tags and explain probes on rows.

#include <string>
#include <vector>

#include "fbmq/fbmq.h"
#include "gtest/gtest.h"
#include "tests/test_db.h"

namespace fbmq {
namespace {

const char* kLog =
    "CREATE TABLE log (id INTEGER, level TEXT, msg TEXT, host TEXT);"
    "INSERT INTO log VALUES (1, 'INFO', 'started', 'a');"
    "INSERT INTO log VALUES (2, 'WARN', 'slow Timeout', 'b');"
    "INSERT INTO log VALUES (3, 'ERROR', 'timeout after 30s', NULL);"
    "INSERT INTO log VALUES (4, 'error', 'disk full', 'a');";

std::vector<std::string> Ids(const Results& r) {
  std::vector<std::string> ids;
  for (const RecordBatch& b : r.batches()) {
    for (size_t i = 0; i < b.size(); ++i) {
      ids.emplace_back(b.attribute(i, "id"));
    }
  }
  return ids;
}

std::vector<std::string> Keep(const TestDb& db, const Filter& f) {
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite", .connection = db.path(), .table = "log"};
  spec.filter = f;
  auto s = MustCreate(ctx, spec);
  if (s == nullptr) return {};
  Results r = s->Read();
  EXPECT_TRUE(r.ok()) << r.error();
  return Ids(r);
}

using V = std::vector<std::string>;

TEST(FilterTest, TextPredicates) {
  TestDb db("filters", kLog);
  EXPECT_EQ(Keep(db, Filter::AttrEquals("level", "ERROR")), V{"3"});
  EXPECT_EQ(Keep(db, Filter::AttrEquals("level", "error", Case::kInsensitive)),
            (V{"3", "4"}));
  EXPECT_EQ(Keep(db, Filter::Text(FieldRef::Attr("msg"), TextOp::kPrefix,
                                  "slow")),
            V{"2"});
  EXPECT_EQ(Keep(db, Filter::AttrContains("msg", "timeout")), V{"3"});
  EXPECT_EQ(Keep(db, Filter::AttrContains("msg", "TIMEOUT", Case::kInsensitive)),
            (V{"2", "3"}));
  // A NULL column is a missing attribute: "".
  EXPECT_EQ(Keep(db, Filter::Exists(FieldRef::Attr("host"))),
            (V{"1", "2", "4"}));
  EXPECT_EQ(Keep(db, Filter::AttrEquals("host", "")), V{"3"});
  // The raw text is the row as JSON.
  EXPECT_EQ(Keep(db, Filter::Contains("\"host\":null")), V{"3"});
  EXPECT_EQ(Keep(db, Filter::Contains("\"id\":4,")), V{"4"});
}

TEST(FilterTest, Combinations) {
  TestDb db("combos", kLog);
  const Filter err = Filter::AttrEquals("level", "error", Case::kInsensitive);
  const Filter host_a = Filter::AttrEquals("host", "a");
  EXPECT_EQ(Keep(db, err && host_a), V{"4"});
  EXPECT_EQ(Keep(db, err || host_a), (V{"1", "3", "4"}));
  EXPECT_EQ(Keep(db, !err), (V{"1", "2"}));
  EXPECT_EQ(Keep(db, !(err || host_a)), V{"2"});
  EXPECT_EQ(Keep(db, Filter::None()), V{});
  EXPECT_EQ(Keep(db, !Filter::None()), (V{"1", "2", "3", "4"}));
  EXPECT_EQ(Keep(db, Filter::ContainsAny({"full", "started"})), (V{"1", "4"}));
}

TEST(FilterTest, Regex) {
  TestDb db("regex", kLog);
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite", .connection = db.path(), .table = "log"};
  spec.filter = Filter::Regex("after \\d+s", FieldRef::Attr("msg"));
  Result<std::unique_ptr<Session>> s = Session::Create(ctx, spec);
#if defined(FBMQ_WITH_PCRE2)
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(Ids((*s)->Read()), V{"3"});
#else
  EXPECT_EQ(s.status().code(), StatusCode::kUnsupported);
#endif
}

TEST(FilterTest, MatchTagsKeepRowsAndSayWhichPassed) {
  TestDb db("tags", kLog);
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite", .connection = db.path(), .table = "log"};
  spec.filter = Filter::AttrEquals("level", "ERROR");
  spec.tags = {Filter::AttrEquals("host", "a"),
               Filter::AttrContains("msg", "Timeout")};
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(Ids(r), (V{"1", "2", "3", "4"}));
  const auto masks = r.batches()[0].tag_masks();
  ASSERT_EQ(masks.size(), 4u);
  EXPECT_EQ(masks[0], 0b010u);  // host a only
  EXPECT_EQ(masks[1], 0b100u);  // Timeout only
  EXPECT_EQ(masks[2], 0b001u);  // the filter only
  EXPECT_EQ(masks[3], 0b010u);
  EXPECT_EQ(r.rows_matched(), 1u);
  EXPECT_EQ(r.rows_tagged(), 3u);
}

TEST(FilterTest, ExplainKeepsEveryRowWithItsProbes) {
  TestDb db("explain", kLog);
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite", .connection = db.path(), .table = "log"};
  spec.filter = Filter::AttrEquals("host", "b");
  spec.probes = {Filter::AttrEquals("level", "INFO"),
                 Filter::Exists(FieldRef::Attr("host"))};
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  ASSERT_TRUE(r.ok());
  const RecordBatch& b = r.batches()[0];
  ASSERT_EQ(b.size(), 4u);
  ASSERT_EQ(b.probe_words(), 1u);
  EXPECT_EQ(b.probes()[0], 0b11u);
  EXPECT_EQ(b.probes()[1], 0b10u);
  EXPECT_EQ(b.probes()[2], 0b00u);
  EXPECT_EQ(b.tag_masks()[1], 1u);  // Row 2 passed the filter.
  EXPECT_EQ(b.tag_masks()[0], 0u);
  EXPECT_EQ(r.rows_matched(), 1u);
  EXPECT_EQ(r.rows_tagged(), 0u);
}

}  // namespace
}  // namespace fbmq
