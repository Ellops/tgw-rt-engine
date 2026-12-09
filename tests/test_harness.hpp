#pragma once

#include <cmath>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace tgw::test {

class AssertionFailure : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

inline void fail(const char* expr, const char* file, int line) {
  std::ostringstream oss;
  oss << file << ":" << line << ": assertion failed: " << expr;
  throw AssertionFailure(oss.str());
}

inline void fail_near(double a, double b, double eps, const char* file, int line) {
  std::ostringstream oss;
  oss << file << ":" << line << ": expected |" << a << " - " << b << "| <= " << eps;
  throw AssertionFailure(oss.str());
}

} // namespace tgw::test

#define TGW_ASSERT(expr)                                                  \
  do {                                                                    \
    if (!(expr)) {                                                        \
      ::tgw::test::fail(#expr, __FILE__, __LINE__);                       \
    }                                                                     \
  } while (false)

#define TGW_ASSERT_EQ(a, b) TGW_ASSERT((a) == (b))

#define TGW_ASSERT_NEAR(a, b, eps)                                        \
  do {                                                                    \
    const double _va = static_cast<double>(a);                            \
    const double _vb = static_cast<double>(b);                            \
    const double _ve = static_cast<double>(eps);                          \
    if (!(std::fabs(_va - _vb) <= _ve)) {                                 \
      ::tgw::test::fail_near(_va, _vb, _ve, __FILE__, __LINE__);          \
    }                                                                     \
  } while (false)

#define TGW_RUN_TEST(fn)                                                  \
  do {                                                                    \
    std::cout << "  [RUN ] " << #fn << std::endl;                         \
    try {                                                                 \
      fn();                                                               \
    } catch (const std::exception& e) {                                   \
      std::cerr << "  [FAIL] " << #fn << ": " << e.what() << std::endl;   \
      return 1;                                                           \
    }                                                                     \
    std::cout << "  [PASS] " << #fn << std::endl;                         \
  } while (false)
