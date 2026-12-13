// Smoke test for the installed package: parse a tick timestamp via cratchet::core.
#include <cratchet/timestamp.hpp>
#include <cstdint>
#include <iostream>

int main() {
  const auto ns = cratchet::parse_rfc3339_ns("2026-11-18T01:02:03.123456Z");
  if (!ns) {
    std::cerr << "parse failed\n";
    return 1;
  }
  // 2026-11-18T01:02:03Z = 1794963723 s
  constexpr std::int64_t expected = 1'794'963'723'123'456'000;
  if (*ns != expected) {
    std::cerr << "unexpected value " << *ns << "\n";
    return 1;
  }
  std::cout << *ns << "\n";
  return 0;
}
