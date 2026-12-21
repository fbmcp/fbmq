// Author: Ioannis Brant-Ioannidis

#include "src/core/conn_string.h"

#include <string>

#include "gtest/gtest.h"

namespace fbmq::internal {
namespace {

TEST(ConnStringTest, ReadsKeyValues) {
  Settings s;
  std::string error;
  ASSERT_TRUE(ParseKeyValues("Host=db  port = 3306 password='a b\\'c' user=r\\ x",
                             &s, &error))
      << error;
  ASSERT_EQ(s.size(), 4u);
  EXPECT_EQ(s[0], (std::pair<std::string, std::string>{"host", "db"}));
  EXPECT_EQ(s[1].second, "3306");
  EXPECT_EQ(s[2].second, "a b'c");
  EXPECT_EQ(s[3].second, "r x");
  EXPECT_FALSE(ParseKeyValues("host", &s, &error));
  EXPECT_FALSE(ParseKeyValues("host='db", &s, &error));
  EXPECT_TRUE(ParseKeyValues("  ", &s, &error));
  EXPECT_TRUE(s.empty());
}

TEST(ConnStringTest, ReadsOdbc) {
  Settings s;
  std::string error;
  ASSERT_TRUE(ParseOdbc("Server=db,1433; Database = shop;PWD={a;b}}c};", &s,
                        &error))
      << error;
  ASSERT_EQ(s.size(), 3u);
  EXPECT_EQ(s[0], (std::pair<std::string, std::string>{"server", "db,1433"}));
  EXPECT_EQ(s[1].second, "shop");
  EXPECT_EQ(s[2].second, "a;b}c");
  EXPECT_FALSE(ParseOdbc("PWD={open", &s, &error));
  EXPECT_FALSE(ParseOdbc("PWD={a}b", &s, &error));
  EXPECT_FALSE(ParseOdbc("PWD=a}b", &s, &error));
  EXPECT_FALSE(ParseOdbc("Server", &s, &error));
  EXPECT_EQ(OdbcValue("plain"), "plain");
  EXPECT_EQ(OdbcValue("a;b}c"), "{a;b}}c}");
  EXPECT_EQ(OdbcValue(""), "{}");
}

TEST(ConnStringTest, OnlyAllowedKeysOnce) {
  Settings s = {{"server", "db"}, {"driver", "/tmp/evil.so"}};
  std::string error;
  EXPECT_FALSE(OnlyKeys(s, {"server", "database"}, &error));
  EXPECT_NE(error.find("driver"), std::string::npos);
  s = {{"server", "a"}, {"server", "b"}};
  EXPECT_FALSE(OnlyKeys(s, {"server"}, &error));
  s = {{"server", "a"}};
  EXPECT_TRUE(OnlyKeys(s, {"server"}, &error));
  ASSERT_NE(Find(s, "server"), nullptr);
  EXPECT_EQ(Find(s, "port"), nullptr);
}

}  // namespace
}  // namespace fbmq::internal
