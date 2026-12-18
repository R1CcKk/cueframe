#include "test_harness.hpp"

#include <exception>
#include <iostream>

int main() {
  int passed = 0;
  int failed = 0;

  for (const auto& tc : cueframe::test::registry()) {
    try {
      tc.fn();
      std::cout << "[ PASS ] " << tc.name << "\n";
      ++passed;
    } catch (const std::exception& ex) {
      std::cerr << "[ FAIL ] " << tc.name << " -> " << ex.what() << "\n";
      ++failed;
    }
  }

  std::cout << "--------------------------------------------------\n";
  std::cout << "TOTAL: " << (passed + failed) << "   PASSED: " << passed
            << "   FAILED: " << failed << "\n";
  return (failed == 0) ? 0 : 1;
}
