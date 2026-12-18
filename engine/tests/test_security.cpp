#include "cueframe/security/security.hpp"
#include "test_harness.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <string_view>

CUEFRAME_TEST(security_token_generation_and_constant_time_verify) {
  const std::string t1 = cueframe::security::generate_session_token_hex();
  const std::string t2 = cueframe::security::generate_session_token_hex();

  CF_REQUIRE_EQ(t1.size(), 64U);
  CF_REQUIRE_EQ(t2.size(), 64U);
  CF_REQUIRE(t1 != t2);

  CF_REQUIRE(cueframe::security::verify_token_constant_time(t1, t1));
  CF_REQUIRE(!cueframe::security::verify_token_constant_time(t1, t2));
  CF_REQUIRE(!cueframe::security::verify_token_constant_time(t1, "short"));
  CF_REQUIRE(!cueframe::security::verify_token_constant_time("", ""));
}

CUEFRAME_TEST(security_loopback_and_origin_guards) {
  CF_REQUIRE(cueframe::security::validate_loopback_bind("127.0.0.1"));
  CF_REQUIRE(cueframe::security::validate_loopback_bind("::1"));
  CF_REQUIRE(!cueframe::security::validate_loopback_bind("0.0.0.0"));
  CF_REQUIRE(!cueframe::security::validate_loopback_bind("192.168.1.10"));

  constexpr std::array<std::string_view, 2> kAllowed = {"http://127.0.0.1:5173", "app://cueframe"};
  CF_REQUIRE(cueframe::security::validate_origin("app://cueframe", kAllowed));
  CF_REQUIRE(!cueframe::security::validate_origin("https://evil.example.com", kAllowed));
  CF_REQUIRE(!cueframe::security::validate_origin("", kAllowed));
}

CUEFRAME_TEST(security_path_traversal_confinement) {
  const std::filesystem::path base =
      std::filesystem::temp_directory_path() / "cueframe_sec_test_deck";
  std::filesystem::create_directories(base / "assets");
  {
    std::ofstream f(base / "assets" / "latency.csv");
    f << "step,ms\n1,12\n";
  }

  const auto valid = cueframe::security::resolve_confined_path(base, "assets/latency.csv");
  CF_REQUIRE(valid.has_value());

  const auto escape1 = cueframe::security::resolve_confined_path(base, "../../etc/passwd");
  CF_REQUIRE(!escape1.has_value());

  const auto escape2 = cueframe::security::resolve_confined_path(base, "/etc/passwd");
  CF_REQUIRE(!escape2.has_value());

  std::filesystem::remove_all(base);
}

CUEFRAME_TEST(security_sha256_nist_vectors) {
  CF_REQUIRE_EQ(cueframe::security::sha256_hex(""),
                "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  CF_REQUIRE_EQ(cueframe::security::sha256_hex("abc"),
                "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}
