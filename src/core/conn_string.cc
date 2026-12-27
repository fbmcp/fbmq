// Author: Ioannis Brant-Ioannidis

#include "src/core/conn_string.h"

#include <algorithm>
#include <cctype>

namespace fbmq::internal {

namespace {

std::string Lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

std::string_view Trim(std::string_view s) {
  while (!s.empty() && IsSpace(s.front())) s.remove_prefix(1);
  while (!s.empty() && IsSpace(s.back())) s.remove_suffix(1);
  return s;
}

}  // namespace

bool ParseKeyValues(std::string_view text, Settings* out, std::string* error) {
  out->clear();
  size_t i = 0;
  const size_t n = text.size();
  for (;;) {
    while (i < n && IsSpace(text[i])) ++i;
    if (i == n) return true;
    const size_t key_start = i;
    while (i < n && text[i] != '=' && !IsSpace(text[i])) ++i;
    const std::string_view key = text.substr(key_start, i - key_start);
    while (i < n && IsSpace(text[i])) ++i;
    if (key.empty() || i == n || text[i] != '=') {
      error->assign("expected key=value in the connection string");
      return false;
    }
    ++i;
    while (i < n && IsSpace(text[i])) ++i;
    std::string value;
    if (i < n && text[i] == '\'') {
      ++i;
      bool closed = false;
      while (i < n) {
        const char c = text[i++];
        if (c == '\\' && i < n) {
          value.push_back(text[i++]);
        } else if (c == '\'') {
          closed = true;
          break;
        } else {
          value.push_back(c);
        }
      }
      if (!closed) {
        error->assign("unterminated quote in the connection string");
        return false;
      }
    } else {
      while (i < n && !IsSpace(text[i])) {
        const char c = text[i++];
        if (c == '\\' && i < n) {
          value.push_back(text[i++]);
        } else {
          value.push_back(c);
        }
      }
    }
    if (value.find('\0') != std::string::npos) {
      error->assign("NUL in the connection string");
      return false;
    }
    out->emplace_back(Lower(key), std::move(value));
  }
}

bool ParseOdbc(std::string_view text, Settings* out, std::string* error) {
  out->clear();
  size_t i = 0;
  const size_t n = text.size();
  while (i < n) {
    const size_t eq = text.find('=', i);
    const size_t semi = text.find(';', i);
    if (semi != std::string_view::npos &&
        (eq == std::string_view::npos || semi < eq)) {
      // An empty setting ("a=1;;b=2") or only spaces.
      if (!Trim(text.substr(i, semi - i)).empty()) {
        error->assign("expected key=value in the connection string");
        return false;
      }
      i = semi + 1;
      continue;
    }
    if (eq == std::string_view::npos) {
      if (!Trim(text.substr(i)).empty()) {
        error->assign("expected key=value in the connection string");
        return false;
      }
      break;
    }
    const std::string_view key = Trim(text.substr(i, eq - i));
    if (key.empty()) {
      error->assign("expected key=value in the connection string");
      return false;
    }
    i = eq + 1;
    while (i < n && IsSpace(text[i])) ++i;
    std::string value;
    if (i < n && text[i] == '{') {
      ++i;
      bool closed = false;
      while (i < n) {
        const char c = text[i++];
        if (c == '}') {
          if (i < n && text[i] == '}') {
            value.push_back('}');
            ++i;
          } else {
            closed = true;
            break;
          }
        } else {
          value.push_back(c);
        }
      }
      if (!closed) {
        error->assign("unterminated brace in the connection string");
        return false;
      }
      while (i < n && IsSpace(text[i])) ++i;
      if (i < n && text[i] != ';') {
        error->assign("text after a braced value in the connection string");
        return false;
      }
    } else {
      const size_t end = text.find(';', i);
      const std::string_view raw = Trim(text.substr(
          i, end == std::string_view::npos ? std::string_view::npos : end - i));
      if (raw.find_first_of("{}") != std::string_view::npos) {
        error->assign("a value with { or } must be in braces");
        return false;
      }
      value.assign(raw);
      i = end == std::string_view::npos ? n : end;
    }
    if (i < n) ++i;  // The ';'.
    if (value.find('\0') != std::string::npos) {
      error->assign("NUL in the connection string");
      return false;
    }
    out->emplace_back(Lower(key), std::move(value));
  }
  return true;
}

std::string OdbcValue(std::string_view value) {
  const bool plain = !value.empty() &&
                     value.find_first_of(";{}= \t") == std::string_view::npos;
  if (plain) return std::string(value);
  std::string out = "{";
  for (char c : value) {
    if (c == '}') out.push_back('}');
    out.push_back(c);
  }
  out.push_back('}');
  return out;
}

bool OnlyKeys(const Settings& settings,
              std::initializer_list<std::string_view> allowed,
              std::string* error) {
  for (size_t i = 0; i < settings.size(); ++i) {
    const std::string& key = settings[i].first;
    if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
      std::string list;
      for (std::string_view a : allowed) {
        if (!list.empty()) list += ", ";
        list += a;
      }
      error->assign("the connection string may not set " + key +
                    " (allowed: " + list + ")");
      return false;
    }
    for (size_t j = 0; j < i; ++j) {
      if (settings[j].first == key) {
        error->assign("the connection string sets " + key + " twice");
        return false;
      }
    }
  }
  return true;
}

const std::string* Find(const Settings& settings, std::string_view key) {
  for (const auto& [k, v] : settings) {
    if (k == key) return &v;
  }
  return nullptr;
}

}  // namespace fbmq::internal
