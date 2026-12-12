#include <cstdlib>
#include <iostream>

#include "wattguard/version.hpp"

int main() {
  if (wattguard::version().empty()) {
    std::cerr << "FAIL: wattguard::version() returned empty string\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
