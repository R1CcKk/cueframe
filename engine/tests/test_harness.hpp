#pragma once

#include <cmath>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace cueframe::test {

struct TestCase {
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> tests;
  return tests;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) {
    registry().push_back(TestCase{.name = name, .fn = std::move(fn)});
  }
};

inline void fail(const char* expr, const char* file, int line, const std::string& detail = "") {
  std::ostringstream oss;
  oss << file << ":" << line << " assertion failed: " << expr;
  if (!detail.empty()) {
    oss << " (" << detail << ")";
  }
  throw std::runtime_error(oss.str());
}

} // namespace cueframe::test

#define CUEFRAME_TEST(test_name)                                                                   \
  static void test_fn_##test_name();                                                               \
  static ::cueframe::test::Registrar registrar_##test_name(#test_name, test_fn_##test_name);       \
  static void test_fn_##test_name()

#define CF_REQUIRE(cond)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      ::cueframe::test::fail(#cond, __FILE__, __LINE__);                                           \
    }                                                                                              \
  } while (false)

#define CF_REQUIRE_EQ(lhs, rhs)                                                                    \
  do {                                                                                             \
    const auto& lhs_v = (lhs);                                                                     \
    const auto& rhs_v = (rhs);                                                                     \
    if (!(lhs_v == rhs_v)) {                                                                       \
      std::ostringstream detail_oss;                                                               \
      detail_oss << "lhs != rhs";                                                                  \
      ::cueframe::test::fail(#lhs " == " #rhs, __FILE__, __LINE__, detail_oss.str());              \
    }                                                                                              \
  } while (false)

#define CF_REQUIRE_NEAR(lhs, rhs, eps)                                                             \
  do {                                                                                             \
    const double d = std::fabs(static_cast<double>(lhs) - static_cast<double>(rhs));               \
    if (d > static_cast<double>(eps)) {                                                            \
      ::cueframe::test::fail(#lhs " ~= " #rhs, __FILE__, __LINE__);                                \
    }                                                                                              \
  } while (false)
