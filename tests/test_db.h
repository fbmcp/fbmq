// Author: Ioannis Brant-Ioannidis

// A throwaway SQLite database for tests.

#ifndef FBMQ_TESTS_TEST_DB_H_
#define FBMQ_TESTS_TEST_DB_H_

#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <sqlite3.h>

#include "gtest/gtest.h"

#include "fbmq/fbmq.h"

namespace fbmq {

class TestDb {
 public:
  // Creates a new database file and runs `sql` in it.
  TestDb(const std::string& name, const std::string& sql) {
    static std::atomic<int> counter{0};
    path_ = (std::filesystem::temp_directory_path() /
             ("fbmq_" + name + "_" + std::to_string(::getpid()) + "_" +
              std::to_string(counter++) + ".db"))
                .string();
    std::filesystem::remove(path_);
    Exec(sql);
  }
  ~TestDb() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  TestDb(const TestDb&) = delete;
  TestDb& operator=(const TestDb&) = delete;

  const std::string& path() const { return path_; }

  // Runs more SQL with write access.
  void Exec(const std::string& sql) const {
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(path_.c_str(), &db), SQLITE_OK);
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err);
    EXPECT_EQ(rc, SQLITE_OK) << (err != nullptr ? err : "");
    sqlite3_free(err);
    sqlite3_close(db);
  }

 private:
  std::string path_;
};

// The kept records of `r`, as (attributes "k=v;...", raw) pairs.
inline std::vector<std::string> Rows(const Results& r) {
  std::vector<std::string> out;
  for (const RecordBatch& b : r.batches()) {
    for (size_t i = 0; i < b.size(); ++i) {
      std::string row;
      for (uint32_t a = b.attr_begin(i); a < b.attr_begin(i) + b.attr_count(i);
           ++a) {
        if (!row.empty()) row += ';';
        row += std::string(b.attr_key(a)) + "=" + std::string(b.attr_value(a));
      }
      out.push_back(std::move(row));
    }
  }
  return out;
}

inline std::unique_ptr<Session> MustCreate(const Context& ctx,
                                           SessionSpec spec) {
  Result<std::unique_ptr<Session>> s = Session::Create(ctx, std::move(spec));
  EXPECT_TRUE(s.ok()) << StatusCodeName(s.status().code());
  return s.ok() ? std::move(*s) : nullptr;
}

}  // namespace fbmq

#endif  // FBMQ_TESTS_TEST_DB_H_
