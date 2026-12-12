#include <iostream>

#include "wattguard/version.hpp"

int main() {
  std::cout << "wattguard " << wattguard::version() << '\n';
  return 0;
}
