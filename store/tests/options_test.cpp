// SPDX-License-Identifier: MIT
#include "eros/store/options.hpp"

#include "options_internal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fcntl.h>
#include <libpq-fe.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace eros::store;

namespace {

using Vars = std::map<std::string, std::string, std::less<>>;

EnvLookup env_of(Vars vars) {
  return [vars = std::move(vars)](std::string_view name) -> std::optional<std::string> {
    const auto it = vars.find(name);
    if (it == vars.end()) {
      return std::nullopt;
    }
    return it->second;
  };
}

// An environment that has no PG* variable but a home directory nothing is in.
Vars plain_vars() { return {{"HOME", "/nonexistent-home"}}; }

// The environment the oracle table below was recorded under.
Vars pinned_vars() {
  return {
      {"HOME", "/nonexistent-home"},
      {"PGHOST", "envhost"},
      {"PGUSER", "envuser"},
      {"PGPORT", "5433"},
  };
}

ConnectOptions parsed(std::string_view url, Vars vars = plain_vars()) {
  const auto result = parse_url(url, env_of(std::move(vars)));
  INFO(url);
  if (!result) {
    FAIL(to_string(result.error()));
  }
  return *result;
}

std::string failure(std::string_view url, Vars vars = plain_vars()) {
  const auto result = parse_url(url, env_of(std::move(vars)));
  INFO(url);
  REQUIRE(!result.has_value());
  CHECK(result.error().kind == ErrorKind::Configuration);
  return to_string(result.error());
}

std::string os_user_name() {
  std::array<char, 16384> buffer{};
  passwd entry{};
  passwd* found = nullptr;
  REQUIRE(getpwuid_r(geteuid(), &entry, buffer.data(), buffer.size(), &found) == 0);
  REQUIRE(found != nullptr);
  return entry.pw_name;
}

// The fields of one parse, as sqlx's getters show them; the defaults are those of `pinned_vars`.
struct Fields {
  std::string host = "envhost";
  std::uint16_t port = 5433;
  std::optional<std::string> socket = std::nullopt;
  std::string username = "envuser";
  std::optional<std::string> password = std::nullopt;
  std::optional<std::string> database = std::nullopt;
  SslMode ssl_mode = SslMode::Prefer;
  std::optional<std::string> ssl_root_cert = std::nullopt;
  std::optional<std::string> ssl_client_cert = std::nullopt;
  std::optional<std::string> ssl_client_key = std::nullopt;
  std::optional<std::string> application_name = std::nullopt;
  std::optional<std::string> options = std::nullopt;
};

void check_fields(const ConnectOptions& got, const Fields& want) {
  CHECK(got.host == want.host);
  CHECK(got.port == want.port);
  CHECK(got.socket == want.socket);
  CHECK(got.username == want.username);
  CHECK(got.password == want.password);
  CHECK(got.database == want.database);
  CHECK(got.ssl_mode == want.ssl_mode);
  CHECK(got.ssl_root_cert == want.ssl_root_cert);
  CHECK(got.ssl_client_cert == want.ssl_client_cert);
  CHECK(got.ssl_client_key == want.ssl_client_key);
  CHECK(got.application_name == want.application_name);
  CHECK(got.options == want.options);
}

std::optional<std::string> param(const std::vector<std::pair<std::string, std::string>>& params,
                                 std::string_view key) {
  for (const auto& [name, value] : params) {
    if (name == key) {
      return value;
    }
  }
  return std::nullopt;
}

// The value, which the test cannot go on without; a missing one fails the test.
std::string required(const std::optional<std::string>& value) {
  if (!value) {
    throw std::runtime_error("a value the test needs is missing");
  }
  return *value;
}

// `-c` settings sqlx sends as startup parameters.
constexpr std::string_view kSessionOptions =
    R"(-c DateStyle=ISO,\ MDY -c TimeZone=UTC -c extra_float_digits=2)";

} // namespace

// Every `#[test]` of sqlx-postgres 0.8.6 `options/parse.rs`, with its input and the fields it
// asserts. The three that compare `build_url()` with the input are re-expressed as the fields the
// URL parses into: the port has no `build_url`.
TEST_CASE("options::sqlx_parse_cases") {
  SECTION("it_parses_socket_correctly_from_parameter") {
    const auto opts = parsed("postgres:///?host=/var/run/postgres/");
    CHECK(opts.socket == "/var/run/postgres/");
  }
  SECTION("it_parses_host_correctly_from_parameter") {
    const auto opts = parsed("postgres:///?host=google.database.com");
    CHECK(opts.socket == std::nullopt);
    CHECK(opts.host == "google.database.com");
  }
  SECTION("it_parses_hostaddr_correctly_from_parameter") {
    const auto opts = parsed("postgres:///?hostaddr=8.8.8.8");
    CHECK(opts.socket == std::nullopt);
    CHECK(opts.host == "8.8.8.8");
  }
  SECTION("it_parses_port_correctly_from_parameter") {
    const auto opts = parsed("postgres:///?port=1234");
    CHECK(opts.socket == std::nullopt);
    CHECK(opts.port == 1234);
  }
  SECTION("it_parses_dbname_correctly_from_parameter") {
    const auto opts = parsed("postgres:///?dbname=some_db");
    CHECK(opts.socket == std::nullopt);
    CHECK(opts.database == "some_db");
  }
  SECTION("it_parses_user_correctly_from_parameter") {
    const auto opts = parsed("postgres:///?user=some_user");
    CHECK(opts.socket == std::nullopt);
    CHECK(opts.username == "some_user");
  }
  SECTION("it_parses_password_correctly_from_parameter") {
    const auto opts = parsed("postgres:///?password=some_pass");
    CHECK(opts.socket == std::nullopt);
    CHECK(opts.password == "some_pass");
  }
  SECTION("it_parses_application_name_correctly_from_parameter") {
    const auto opts = parsed("postgres:///?application_name=some_name");
    CHECK(opts.application_name == "some_name");
  }
  SECTION("it_parses_username_with_at_sign_correctly") {
    const auto opts = parsed("postgres://user@hostname:password@hostname:5432/database");
    CHECK(opts.username == "user@hostname");
    CHECK(opts.password == "password");
    CHECK(opts.host == "hostname");
    CHECK(opts.port == 5432);
    CHECK(opts.database == "database");
  }
  SECTION("it_parses_password_with_non_ascii_chars_correctly") {
    const auto opts = parsed("postgres://username:p@ssw0rd@hostname:5432/database");
    CHECK(opts.password == "p@ssw0rd");
  }
  SECTION("it_parses_socket_correctly_percent_encoded") {
    // sqlx compares `PathBuf`s, which ignore a trailing slash: its `/var/lib/postgres/` is this.
    const auto opts = parsed("postgres://%2Fvar%2Flib%2Fpostgres/database");
    CHECK(opts.socket == "/var/lib/postgres");
  }
  SECTION("it_parses_socket_correctly_with_username_percent_encoded") {
    const auto opts = parsed("postgres://some_user@%2Fvar%2Flib%2Fpostgres/database");
    CHECK(opts.username == "some_user");
    CHECK(opts.socket == "/var/lib/postgres");
    CHECK(opts.database == "database");
  }
  SECTION("it_parses_libpq_options_correctly") {
    const auto opts =
        parsed("postgres:///?options=-c%20synchronous_commit%3Doff%20--search_path%3Dpostgres");
    CHECK(opts.options == "-c synchronous_commit=off --search_path=postgres");
  }
  SECTION("it_parses_sqlx_options_correctly") {
    const auto opts =
        parsed("postgres:///?options[synchronous_commit]=off&options[search_path]=postgres");
    CHECK(opts.options == "-c synchronous_commit=off -c search_path=postgres");
  }
  SECTION("it_returns_the_parsed_url_when_socket") {
    const auto opts = parsed("postgres://username@%2Fvar%2Flib%2Fpostgres/database");
    CHECK(opts.username == "username");
    CHECK(opts.socket == "/var/lib/postgres");
    CHECK(opts.database == "database");
    CHECK(opts.ssl_mode == SslMode::Prefer);
    CHECK(opts.port == 5432);
  }
  SECTION("it_returns_the_parsed_url_when_host") {
    const auto opts = parsed("postgres://username:p@ssw0rd@hostname:5432/database");
    CHECK(opts.username == "username");
    CHECK(opts.password == "p@ssw0rd");
    CHECK(opts.host == "hostname");
    CHECK(opts.port == 5432);
    CHECK(opts.database == "database");
    CHECK(opts.ssl_mode == SslMode::Prefer);
  }
  SECTION("built_url_can_be_parsed") {
    CHECK(parse_url("postgres://username:p@ssw0rd@hostname:5432/database", env_of(plain_vars()))
              .has_value());
  }
  // `test_options_formatting` of `options/mod.rs`: `options()` joins `-c key=value` with spaces.
  SECTION("test_options_formatting") {
    CHECK(parsed("postgres://h/?options[geqo]=off").options == "-c geqo=off");
    CHECK(parsed("postgres://h/?options[geqo]=off&options[search_path]=sqlx").options ==
          "-c geqo=off -c search_path=sqlx");
    CHECK(parsed("postgres://h/").options == std::nullopt);
  }
}

// Inputs and results recorded from sqlx-postgres 0.8.6 itself (`PgConnectOptions::from_str`)
// under `pinned_vars`.
TEST_CASE("options::sqlx_recorded_cases") {
  const std::string replacement = "\xEF\xBF\xBD";
  const std::vector<std::pair<std::string, Fields>> cases = {
      {"postgres:///", {}},
      {"postgres:///db", {.database = "db"}},
      {"postgres://u@h/db?foo=bar", {.host = "h", .username = "u", .database = "db"}},
      {
          "postgres://u:p@[::1]:5433/db",
          {.host = "[::1]", .username = "u", .password = "p", .database = "db"},
      },
      {"postgres://u@h:/db", {.host = "h", .username = "u", .database = "db"}},
      {"postgres://u@h:5432", {.host = "h", .port = 5432, .username = "u"}},
      {"postgres://@h", {.host = "h"}},
      {"postgres://:pw@h", {.host = "h", .password = "pw"}},
      {"postgres://u:@h/db", {.host = "h", .username = "u", .database = "db"}},
      {
          "postgres://u:p:q@h/db",
          {.host = "h", .username = "u", .password = "p:q", .database = "db"},
      },
      {"postgres://h/db%20x", {.host = "h", .database = "db x"}},
      {"postgres://h//db", {.host = "h", .database = "db"}},
      {"postgres://h/db/more", {.host = "h", .database = "db/more"}},
      {"postgres://h/db%2Fx", {.host = "h", .database = "db/x"}},
      {"postgres://h/db%00", {.host = "h", .database = std::string("db\0", 3)}},
      {"postgres://h/a b", {.host = "h", .database = "a b"}},
      {"postgres://h/db;x", {.host = "h", .database = "db;x"}},
      {"postgres://h/db?a=b;c=d", {.host = "h", .database = "db"}},
      {"postgres://h/db#frag", {.host = "h", .database = "db"}},
      {"  postgres://h/db  ", {.host = "h", .database = "db"}},
      {"postgres://u@h/dbé", {.host = "h", .username = "u", .database = "dbé"}},
      {
          "postgres://üser:pässword@h/dbé",
          {.host = "h", .username = "üser", .password = "pässword", .database = "dbé"},
      },
      {"postgres://u%2Fx@%2Ftmp%2Fsock", {.socket = "/tmp/sock", .username = "u/x"}},
      {
          "postgres://u@%2Ftmp%2Fsock:6000/db",
          {.port = 6000, .socket = "/tmp/sock", .username = "u", .database = "db"},
      },
      {"postgres://%2F/db", {.socket = "/", .database = "db"}},
      {
          "postgres://%2Fvar%2Frun%2Fpostgresql/db",
          {.socket = "/var/run/postgresql", .database = "db"},
      },
      {"postgres://%2Ftmp/db?host=h2", {.host = "h2", .socket = "/tmp", .database = "db"}},
      {
          "postgres://u@h/db?host=%2Fsock",
          {.host = "h", .socket = "/sock", .username = "u", .database = "db"},
      },
      {"postgres://h/?host=/a%2Fb", {.host = "h", .socket = "/a/b"}},
      {"postgres://h/?host=/tmp&port=1", {.host = "h", .port = 1, .socket = "/tmp"}},
      {"postgres://h/?host=", {.host = ""}},
      {"postgres://h/?host=%FF", {.host = replacement}},
      {"postgres://h/?hostaddr=8.8.8.8&host=x", {.host = "x"}},
      {"postgres://[::1]/db", {.host = "[::1]", .database = "db"}},
      {"postgres://[::1]:5433", {.host = "[::1]"}},
      {"postgres://[::ffff:1.2.3.4]/db", {.host = "[::ffff:102:304]", .database = "db"}},
      {"postgres://H.Example.COM/db", {.host = "H.Example.COM", .database = "db"}},
      {"postgres://127.0.0.1/db", {.host = "127.0.0.1", .database = "db"}},
      {"postgres://0x7f.1/db", {.host = "0x7f.1", .database = "db"}},
      {"postgres://xn--bad@x/db", {.host = "x", .username = "xn--bad", .database = "db"}},
      {"postgres://h?x=1", {.host = "h"}},
      {"postgres://h:0/db", {.host = "h", .port = 0, .database = "db"}},
      {"mysql://h/db", {.host = "h", .database = "db"}},
      {"postgresql://h/db", {.host = "h", .database = "db"}},
      {"http://h/db", {.host = "h", .database = "db"}},
      {"postgres://h/?port=65535", {.host = "h", .port = 65535}},
      {"postgres://h/?port=1&port=2", {.host = "h", .port = 2}},
      {"postgres://h/?hostaddr=1.2.3.4", {.host = "1.2.3.4"}},
      {"postgres://h/?hostaddr=::1", {.host = "::1"}},
      {"postgres://h/?hostaddr=::ffff:1.2.3.4", {.host = "::ffff:1.2.3.4"}},
      {"postgres://h/?hostaddr=0.0.0.0", {.host = "0.0.0.0"}},
      {"postgres://h/?hostaddr=1:2:3:4:5:6:7:8", {.host = "1:2:3:4:5:6:7:8"}},
      {"postgres://h/?hostaddr=1:2:3:4:5:6:1.2.3.4", {.host = "1:2:3:4:5:6:1.2.3.4"}},
      {"postgres://h/?hostaddr=ABCD::EF01", {.host = "ABCD::EF01"}},
      {"postgres://h/?hostaddr=0000::1", {.host = "0000::1"}},
      {"postgres://h/?dbname=%FF", {.host = "h", .database = replacement}},
      {"postgres://h/?dbname=", {.host = "h", .database = ""}},
      {"postgres://h/?user=u2&password=p2", {.host = "h", .username = "u2", .password = "p2"}},
      {"postgres://h/?user=&password=", {.host = "h", .username = "", .password = ""}},
      {"postgres://h/?application_name=a+b%20c", {.host = "h", .application_name = "a b c"}},
      {"postgres://h/?application_name=", {.host = "h", .application_name = ""}},
      {
          "postgres://h/?sslmode=VERIFY-FULL&ssl-ca=/a/b",
          {.host = "h", .ssl_mode = SslMode::VerifyFull, .ssl_root_cert = "/a/b"},
      },
      {
          "postgres://h/db?sslmode=verify-ca&sslrootcert=/ca.pem",
          {
              .host = "h",
              .database = "db",
              .ssl_mode = SslMode::VerifyCa,
              .ssl_root_cert = "/ca.pem",
          },
      },
      {
          "postgres://h/db?sslmode=disable&sslmode=require",
          {.host = "h", .database = "db", .ssl_mode = SslMode::Require},
      },
      {"postgres://h/db?sslmode=Prefer", {.host = "h", .database = "db"}},
      {"postgres://h/db?SSLMODE=require", {.host = "h", .database = "db"}},
      {
          "postgres://h/?sslcert=/c&sslkey=/k&sslrootcert=/r",
          {.host = "h", .ssl_root_cert = "/r", .ssl_client_cert = "/c", .ssl_client_key = "/k"},
      },
      {
          "postgres://h/?ssl-cert=/c&ssl-key=/k&ssl-root-cert=/r",
          {.host = "h", .ssl_root_cert = "/r", .ssl_client_cert = "/c", .ssl_client_key = "/k"},
      },
      {"postgres://h/?ssl-ca=/r", {.host = "h", .ssl_root_cert = "/r"}},
      {"postgres://h/?statement-cache-capacity=5", {.host = "h"}},
      {"postgres://h/db?x=%ZZ", {.host = "h", .database = "db"}},
      {"postgres://h/?=v", {.host = "h"}},
      {"postgres://h/?&&a=b&", {.host = "h"}},
      {
          "postgres://h/?options=-c%20a%3Db&options[x]=y&options=zz",
          {.host = "h", .options = "-c a=b -c x=y zz"},
      },
      {"postgres://h/?options[]=y", {.host = "h", .options = "-c =y"}},
      {"postgres://h/?options[x=y", {.host = "h"}},
      {"postgres://h/?options[x]]=y", {.host = "h", .options = "-c x]=y"}},
      {"postgres://h/?options=a&options[x]=y", {.host = "h", .options = "a -c x=y"}},
      {
          "postgres://h/db?options[a]=b&options[c]=d",
          {.host = "h", .database = "db", .options = "-c a=b -c c=d"},
      },
      {
          "postgres://h/db?options=%20-c%20a%3Db",
          {.host = "h", .database = "db", .options = " -c a=b"},
      },
      {"postgres://h/db?options=%", {.host = "h", .database = "db", .options = "%"}},
      {
          "postgres://u@h/db?options=-c%20TimeZone%3DAsia/Tokyo",
          {.host = "h", .username = "u", .database = "db", .options = "-c TimeZone=Asia/Tokyo"},
      },
      {
          "postgres://u:p@h:6543/db?application_name=x",
          {
              .host = "h",
              .port = 6543,
              .username = "u",
              .password = "p",
              .database = "db",
              .application_name = "x",
          },
      },
  };
  for (const auto& [url, want] : cases) {
    INFO(url);
    check_fields(parsed(url, pinned_vars()), want);
  }
}

// The Display text of the `Error::Configuration` sqlx returns for URLs it refuses, recorded from
// sqlx-postgres 0.8.6.
TEST_CASE("options::sqlx_recorded_errors") {
  const std::string prefix = "error with configuration: ";
  const std::vector<std::pair<std::string, std::string>> cases = {
      // `PgSslMode::from_str` returns a `Configuration` error that `Error::config` wraps again.
      {"postgres://h/db?sslmode=", prefix + prefix + "unknown value \"\" for `ssl_mode`"},
      {"postgres://h/?sslmode=bogus", prefix + prefix + "unknown value \"bogus\" for `ssl_mode`"},
      {
          "postgres://h/?sslmode=require&sslmode=bogus",
          prefix + prefix + "unknown value \"bogus\" for `ssl_mode`",
      },
      // `u16::from_str`, and `usize::from_str` for the cache capacity.
      {"postgres://h/?port=abc", prefix + "invalid digit found in string"},
      {"postgres://h/?port=", prefix + "cannot parse integer from empty string"},
      {"postgres://h/?port=+5", prefix + "invalid digit found in string"},
      {"postgres://h/?port=-1", prefix + "invalid digit found in string"},
      {"postgres://h/db?port=1_0", prefix + "invalid digit found in string"},
      {"postgres://h/db?port=0x10", prefix + "invalid digit found in string"},
      {"postgres://h/?port=65536", prefix + "number too large to fit in target type"},
      {"postgres://h/?port=70000", prefix + "number too large to fit in target type"},
      {"postgres://h/?statement-cache-capacity=abc", prefix + "invalid digit found in string"},
      {
          "postgres://h/?statement-cache-capacity=",
          prefix + "cannot parse integer from empty string",
      },
      {"postgres://h/?statement-cache-capacity=-1", prefix + "invalid digit found in string"},
      {
          "postgres://h/?statement-cache-capacity=18446744073709551616",
          prefix + "number too large to fit in target type",
      },
      // `IpAddr::from_str`.
      {"postgres://h/?hostaddr=notip", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=[::1]", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=01.2.3.4", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=1.2.3.04", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=1.2.3", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=1.2.3.4.5", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=256.1.1.1", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=%201.2.3.4", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=1.2.3.4%20", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=1::2::3", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=:1", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=00000::1", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=12345::1", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=1:2:3:4:5:6:7:8:9", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=1::2:3:4:5:6:7:8", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=::ffff:01.2.3.4", prefix + "invalid IP address syntax"},
      {"postgres://h/?hostaddr=::1%25eth0", prefix + "invalid IP address syntax"},
      // `url::ParseError`.
      {"h/db", prefix + "relative URL without a base"},
      {"", prefix + "relative URL without a base"},
      {"postgres://h:99999/db", prefix + "invalid port number"},
      {"postgres://h:65536/db", prefix + "invalid port number"},
      {"postgres://h:abc", prefix + "invalid port number"},
      {"postgres://h:-1", prefix + "invalid port number"},
      {"postgres://[::1]:abc/db", prefix + "invalid port number"},
      {"postgres://ho st/db", prefix + "invalid domain character"},
      {"postgres://[::1/db", prefix + "invalid IPv6 address"},
      {"postgres://[zz]/db", prefix + "invalid IPv6 address"},
      {"postgres://[::1]x/db", prefix + "invalid IPv6 address"},
      {"postgres://u@/db", prefix + "empty host"},
      {"postgres://:5432/db", prefix + "empty host"},
      {"postgres://u:p@/db", prefix + "empty host"},
      {"postgres://@/db", prefix + "empty host"},
      // `str::Utf8Error` of a percent-decoded part.
      {"postgres://u:p%FF@h/db", prefix + "invalid utf-8 sequence of 1 bytes from index 1"},
      {"postgres://h/%FF", prefix + "invalid utf-8 sequence of 1 bytes from index 0"},
      {"postgres://%FF@h/db", prefix + "invalid utf-8 sequence of 1 bytes from index 0"},
      {"postgres://%2Ftmp%2Fs%FF/db", prefix + "invalid utf-8 sequence of 1 bytes from index 6"},
      {"postgres://h/%E2%82", prefix + "incomplete utf-8 byte sequence from index 0"},
      {"postgres://h/ab%E2%82", prefix + "incomplete utf-8 byte sequence from index 2"},
      {"postgres://h/%F0%90%80", prefix + "incomplete utf-8 byte sequence from index 0"},
      {"postgres://h/%E2%28%A1", prefix + "invalid utf-8 sequence of 1 bytes from index 0"},
      {"postgres://h/%F0%90%28%BC", prefix + "invalid utf-8 sequence of 2 bytes from index 0"},
      {"postgres://h/%C0%80", prefix + "invalid utf-8 sequence of 1 bytes from index 0"},
      {"postgres://h/%ED%A0%80", prefix + "invalid utf-8 sequence of 1 bytes from index 0"},
      {"postgres://h/%F4%90%80%80", prefix + "invalid utf-8 sequence of 1 bytes from index 0"},
      {"postgres://h/%E0%80%80", prefix + "invalid utf-8 sequence of 1 bytes from index 0"},
      {"postgres://h/%80", prefix + "invalid utf-8 sequence of 1 bytes from index 0"},
  };
  for (const auto& [url, text] : cases) {
    CHECK(failure(url, pinned_vars()) == text);
  }
}

TEST_CASE("options::env_defaults") {
  SECTION("PGHOSTADDR comes before PGHOST, and the OS user stands in for PGUSER") {
    Vars vars = plain_vars();
    vars["PGHOSTADDR"] = "10.0.0.1";
    vars["PGHOST"] = "h";
    const auto opts = parsed("postgres:///db", vars);
    CHECK(opts.host == "10.0.0.1");
    CHECK(opts.username == os_user_name());
    CHECK(opts.database == "db");
  }
  SECTION("PGHOST alone") {
    Vars vars = plain_vars();
    vars["PGHOST"] = "h";
    CHECK(parsed("postgres:///db", vars).host == "h");
  }
  SECTION("a host in the URL beats the environment") {
    Vars vars = plain_vars();
    vars["PGHOSTADDR"] = "10.0.0.1";
    CHECK(parsed("postgres://urlhost/db", vars).host == "urlhost");
  }
  SECTION("PGSSLMODE unset gives Prefer") {
    CHECK(parsed("postgres://h/db").ssl_mode == SslMode::Prefer);
  }
  SECTION("PGSSLMODE is read, case-insensitively; a bad value gives Prefer") {
    Vars vars = plain_vars();
    vars["PGSSLMODE"] = "Verify-Full";
    CHECK(parsed("postgres://h/db", vars).ssl_mode == SslMode::VerifyFull);
    vars["PGSSLMODE"] = "bogus";
    CHECK(parsed("postgres://h/db", vars).ssl_mode == SslMode::Prefer);
    vars["PGSSLMODE"] = "disable";
    CHECK(parsed("postgres://h/db?sslmode=require", vars).ssl_mode == SslMode::Require);
  }
  SECTION("PGPORT is read; a bad value gives 5432") {
    Vars vars = plain_vars();
    vars["PGPORT"] = "6000";
    CHECK(parsed("postgres://h/db", vars).port == 6000);
    CHECK(parsed("postgres://h:7000/db", vars).port == 7000);
    vars["PGPORT"] = "nope";
    CHECK(parsed("postgres://h/db", vars).port == 5432);
    vars["PGPORT"] = "70000";
    CHECK(parsed("postgres://h/db", vars).port == 5432);
    CHECK(parsed("postgres://h/db").port == 5432);
  }
  SECTION("PGUSER, PGDATABASE, PGPASSWORD, PGAPPNAME") {
    Vars vars = plain_vars();
    vars["PGUSER"] = "envuser";
    vars["PGDATABASE"] = "envdb";
    vars["PGPASSWORD"] = "envpw";
    vars["PGAPPNAME"] = "envapp";
    const auto opts = parsed("postgres://h", vars);
    CHECK(opts.username == "envuser");
    CHECK(opts.database == "envdb");
    CHECK(opts.password == "envpw");
    CHECK(opts.application_name == "envapp");
    const auto over = parsed("postgres://u:p@h/db?application_name=a", vars);
    CHECK(over.username == "u");
    CHECK(over.database == "db");
    CHECK(over.password == "p");
    CHECK(over.application_name == "a");
  }
  SECTION("a value that is not UTF-8 is unset, as `var(name).ok()` reads it") {
    Vars vars = plain_vars();
    vars["PGUSER"] = "user\xFF";
    vars["PGHOSTADDR"] = "\xFF";
    vars["PGHOST"] = "h";
    vars["PGPASSWORD"] = "pw\xFF";
    vars["PGAPPNAME"] = "\xC3";
    const auto opts = parsed("postgres:///db", vars);
    CHECK(opts.username == os_user_name());
    CHECK(opts.host == "h");
    CHECK(opts.password == std::nullopt);
    CHECK(opts.application_name == std::nullopt);
  }
  SECTION("PGSSLROOTCERT, PGSSLCERT and PGSSLKEY") {
    Vars vars = plain_vars();
    vars["PGSSLROOTCERT"] = "/env/root.crt";
    vars["PGSSLCERT"] = "/env/client.crt";
    vars["PGSSLKEY"] = "/env/client.key";
    const auto opts = parsed("postgres://h/db", vars);
    CHECK(opts.ssl_root_cert == "/env/root.crt");
    CHECK(opts.ssl_client_cert == "/env/client.crt");
    CHECK(opts.ssl_client_key == "/env/client.key");
    CHECK(parsed("postgres://h/db?sslrootcert=/url/root.crt", vars).ssl_root_cert ==
          "/url/root.crt");
  }
  SECTION("PGOPTIONS comes first, and the URL's options follow") {
    Vars vars = plain_vars();
    vars["PGOPTIONS"] = "-c geqo=off";
    CHECK(parsed("postgres://h/db", vars).options == "-c geqo=off");
    CHECK(parsed("postgres://h/db?options[search_path]=s", vars).options ==
          "-c geqo=off -c search_path=s");
    CHECK(parsed("postgres://h/db?options=-c%20x%3Dy", vars).options == "-c geqo=off -c x=y");
  }
  SECTION("with no PGHOST the host is the first socket directory that holds the socket") {
    // No socket for port 1 exists in any of the directories sqlx tries.
    Vars vars = plain_vars();
    vars["PGPORT"] = "1";
    CHECK(parsed("postgres:///db", vars).host == "localhost");
    // With port 5432 it depends on the machine: sqlx tries these directories in this order.
    std::string expected = "localhost";
    for (const std::string_view candidate : {"/var/run/postgresql", "/private/tmp", "/tmp"}) {
      std::error_code ec;
      if (std::filesystem::exists(std::filesystem::path(candidate) / ".s.PGSQL.5432", ec)) {
        expected = candidate;
        break;
      }
    }
    CHECK(parsed("postgres:///db").host == expected);
  }
}

TEST_CASE("options::unknown_parameter_ignored") {
  const auto opts = parsed("postgres://u@h/db?foo=bar");
  CHECK(opts.host == "h");
  CHECK(opts.username == "u");
  CHECK(opts.database == "db");
}

namespace {

// A directory under the system temporary one, removed on destruction.
class TempDir {
public:
  TempDir() {
    static int counter = 0;
    path_ = std::filesystem::temp_directory_path() /
            ("eros_options_test_" + std::to_string(getpid()) + "_" + std::to_string(counter++));
    std::filesystem::create_directories(path_);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
  std::filesystem::path path_;
};

std::filesystem::path write_file(const std::filesystem::path& path, std::string_view contents,
                                 mode_t mode) {
  {
    std::ofstream out(path, std::ios::binary);
    out << contents;
  }
  chmod(path.c_str(), mode);
  return path;
}

} // namespace

// `options/pgpass.rs`: its unit tests, then the lookup the options make through it.
TEST_CASE("options::pgpass_cases") {
  using detail::find_next_field;
  using detail::load_password_from_line;
  using detail::load_password_from_reader;
  using Field = std::optional<std::string>;

  SECTION("test_find_next_field") {
    const auto check = [](std::string_view input, Field field, std::string_view rest) {
      std::string_view line = input;
      CHECK(find_next_field(line) == field);
      CHECK(line == rest);
    };
    // normal field
    check("foo:bar:baz", "foo", "bar:baz");
    // \ escaped
    check("foo\\\\:bar:baz", "foo\\", "bar:baz");
    // : escaped
    check("foo\\::bar:baz", "foo:", "bar:baz");
    // unnecessary escape
    check("foo\\a:bar:baz", "fooa", "bar:baz");
    // other text after escape
    check("foo\\\\a:bar:baz", "foo\\a", "bar:baz");
    // double escape
    check(R"(foo\\\\a:bar:baz)", R"(foo\\a)", "bar:baz");
    // utf8 support
    check("\xF0\x9F\xA6\x80:bar:baz", "\xF0\x9F\xA6\x80", "bar:baz");
    // missing delimiter (eof)
    check("foo", std::nullopt, "foo");
    // missing delimiter after escape
    check("foo\\:", std::nullopt, "foo\\:");
    // missing delimiter after unused trailing escape
    check("foo\\", std::nullopt, "foo\\");
  }

  SECTION("test_load_password_from_line") {
    // normal
    CHECK(load_password_from_line("localhost:5432:bar:foo:baz", "localhost", 5432, "foo", "bar") ==
          "baz");
    // wildcard
    CHECK(load_password_from_line("*:5432:bar:foo:baz", "localhost", 5432, "foo", "bar") == "baz");
    // accept wildcard with missing db
    CHECK(load_password_from_line("localhost:5432:*:foo:baz", "localhost", 5432, "foo",
                                  std::nullopt) == "baz");
    // doesn't match
    CHECK(load_password_from_line("thishost:5432:bar:foo:baz", "thathost", 5432, "foo", "bar") ==
          std::nullopt);
    // malformed entry
    CHECK(load_password_from_line("localhost:5432:bar:foo", "localhost", 5432, "foo", "bar") ==
          std::nullopt);
  }

  SECTION("test_load_password_from_reader") {
    const std::string file = "localhost:5432:bar:foo:baz\n"
                             "# mixed line endings (also a comment!)\n"
                             "*:5432:bar:foo:baz\r\n"
                             "# trailing space, comment with CRLF! \r\n"
                             "thishost:5432:bar:foo:baz \n"
                             "# malformed line \n"
                             "thathost:5432:foobar:foo\n"
                             "# missing trailing newline\n"
                             "localhost:5432:*:foo:baz\n"
                             "        ";
    // normal
    CHECK(load_password_from_reader(file, "localhost", 5432, "foo", "bar") == "baz");
    // wildcard
    CHECK(load_password_from_reader(file, "localhost", 5432, "foo", "foobar") == "baz");
    // accept wildcard with missing db
    CHECK(load_password_from_reader(file, "localhost", 5432, "foo", std::nullopt) == "baz");
    // doesn't match
    CHECK(load_password_from_reader(file, "thathost", 5432, "foo", "foobar") == std::nullopt);
    // a trailing space belongs to the password; so does a carriage return with no newline after it
    CHECK(load_password_from_reader("thishost:5432:bar:foo:baz \n", "thishost", 5432, "foo",
                                    "bar") == "baz ");
    CHECK(load_password_from_reader("h:1:d:u:p\r", "h", 1, "u", "d") == "p\r");
    CHECK(load_password_from_reader("h:1:d:u:p\r\n", "h", 1, "u", "d") == "p");
    // a leading space belongs to the first field
    CHECK(load_password_from_reader(" h:1:d:u:p\n", "h", 1, "u", "d") == std::nullopt);
    // reading stops at a line that is not UTF-8
    CHECK(load_password_from_reader("a:1:d:u:p\n\xFF\nh:1:d:u:q\n", "h", 1, "u", "d") ==
          std::nullopt);
    // the password is the rest of the line, escapes and colons included
    CHECK(load_password_from_reader("h:1:d:u:a\\:b:c\n", "h", 1, "u", "d") == "a\\:b:c");
  }

  SECTION("the password comes from PGPASSFILE, then from ~/.pgpass") {
    const TempDir dir;
    const auto custom = write_file(dir.path() / "custom", "h:5432:db:u:from_custom\n", 0600);
    write_file(dir.path() / ".pgpass", "h:5432:db:u:from_home\nother:5432:db:u:o\n", 0600);
    Vars vars = {{"HOME", dir.path().string()}, {"PGPASSFILE", custom.string()}};
    CHECK(parsed("postgres://u@h:5432/db", vars).password == "from_custom");
    // A PGPASSFILE with no match falls through to the home file.
    CHECK(parsed("postgres://u@other:5432/db", vars).password == "o");
    // No match in either.
    CHECK(parsed("postgres://u@h:5432/nodb", vars).password == std::nullopt);
    // PGPASSFILE that does not exist.
    vars["PGPASSFILE"] = (dir.path() / "missing").string();
    CHECK(parsed("postgres://u@h:5432/db", vars).password == "from_home");
    // An empty PGPASSFILE names nothing.
    vars["PGPASSFILE"] = "";
    CHECK(parsed("postgres://u@h:5432/db", vars).password == "from_home");
  }

  SECTION("a password given by the URL or PGPASSWORD is final") {
    const TempDir dir;
    write_file(dir.path() / ".pgpass", "h:5432:db:u:from_home\n", 0600);
    Vars vars = {{"HOME", dir.path().string()}};
    CHECK(parsed("postgres://u:given@h:5432/db", vars).password == "given");
    CHECK(parsed("postgres://u@h:5432/db?password=given", vars).password == "given");
    vars["PGPASSWORD"] = "env";
    CHECK(parsed("postgres://u@h:5432/db", vars).password == "env");
  }

  SECTION("the lookup uses the final host, port, user and database") {
    const TempDir dir;
    write_file(dir.path() / ".pgpass", "h:6000:*:*:any\nh:5432:db:u:exact\n*:*:*:*:last\n", 0600);
    const Vars vars = {{"HOME", dir.path().string()}};
    CHECK(parsed("postgres://u@h:5432/db", vars).password == "exact");
    CHECK(parsed("postgres://x@h:6000/db", vars).password == "any");
    CHECK(parsed("postgres://x@zz:1/db", vars).password == "last");
    // The home file is read after the URL is parsed: the database name is the one in the URL.
    CHECK(parsed("postgres://u@h:5432?dbname=db", vars).password == "exact");
  }

  SECTION("a password file open to the group or others is ignored on Linux only") {
    const TempDir dir;
    write_file(dir.path() / ".pgpass", "h:5432:db:u:secret\n", 0644);
    const Vars vars = {{"HOME", dir.path().string()}};
#ifdef __linux__
    CHECK(parsed("postgres://u@h:5432/db", vars).password == std::nullopt);
#else
    CHECK(parsed("postgres://u@h:5432/db", vars).password == "secret");
#endif
  }
}

TEST_CASE("options::libpq_params_explicit") {
  const auto params_of = [](std::string_view url, Vars vars = pinned_vars()) {
    return libpq_params(parsed(url, std::move(vars)));
  };

  SECTION("what libpq must not look up itself") {
    const auto params = params_of("postgres://u@h/db");
    // libpq prints a warning for a password file that is not a regular file, such as /dev/null;
    // nothing can be below /dev/null.
    CHECK(param(params, "passfile") == "/dev/null/pgpass");
    CHECK(param(params, "service") == "");
    CHECK(param(params, "client_encoding") == "UTF8");
  }

  SECTION("the session sqlx starts") {
    CHECK(param(params_of("postgres://u@h/db"), "options") == std::string(kSessionOptions));
    // sqlx's startup parameters are applied after the `options` ones, so they win: the user's
    // options come first.
    const auto params = params_of("postgres://u@h/db?options[search_path]=s&options[TimeZone]=X");
    CHECK(param(params, "options") ==
          "-c search_path=s -c TimeZone=X " + std::string(kSessionOptions));
    Vars vars = pinned_vars();
    vars["PGOPTIONS"] = "-c geqo=off";
    CHECK(param(params_of("postgres://u@h/db", vars), "options") ==
          "-c geqo=off " + std::string(kSessionOptions));
  }

  SECTION("host, port, user and database") {
    const auto params = params_of("postgres://u:pw@h:6000/db");
    CHECK(param(params, "host") == "h");
    CHECK(param(params, "port") == "6000");
    CHECK(param(params, "user") == "u");
    CHECK(param(params, "dbname") == "db");
    CHECK(param(params, "password") == "pw");
    // The server's own default for a missing database is the user name.
    CHECK(param(params_of("postgres://u@h"), "dbname") == "u");
    // No password, no keyword: libpq's `PGPASSWORD` is the variable sqlx read too.
    CHECK(param(params_of("postgres://u@h/db"), "password") == std::nullopt);
  }

  SECTION("a socket directory is the host, wherever it came from") {
    CHECK(param(params_of("postgres://%2Fvar%2Frun%2Fpostgresql/db"), "host") ==
          "/var/run/postgresql");
    CHECK(param(params_of("postgres://h/db?host=/tmp"), "host") == "/tmp");
    Vars vars = pinned_vars();
    vars["PGHOST"] = "/var/run/postgresql";
    CHECK(param(params_of("postgres:///db", vars), "host") == "/var/run/postgresql");
  }

  SECTION("an IPv6 host loses its brackets, as sqlx trims them before it connects") {
    CHECK(param(params_of("postgres://[::1]:5433/db"), "host") == "::1");
    CHECK(param(params_of("postgres://h/db?hostaddr=::1"), "host") == "::1");
  }

  SECTION("sslmode: sqlx never negotiates TLS for allow, so libpq must not either") {
    const std::vector<std::pair<std::string_view, std::string_view>> modes = {
        {"disable", "disable"}, {"allow", "disable"},       {"prefer", "prefer"},
        {"require", "require"}, {"verify-ca", "verify-ca"}, {"verify-full", "verify-full"},
    };
    for (const auto& [given, want] : modes) {
      CHECK(param(params_of("postgres://h/db?sslmode=" + std::string(given)), "sslmode") == want);
    }
    CHECK(param(params_of("postgres://h/db"), "sslmode") == "prefer");
  }

  SECTION("client certificates") {
    const auto none = params_of("postgres://h/db");
    CHECK(param(none, "sslcert") == std::nullopt);
    CHECK(param(none, "sslkey") == std::nullopt);
    // sqlx sends no client certificate unless it is given one; libpq would look in `~/.postgresql`.
    CHECK(param(none, "sslcertmode") == "disable");
    const auto some = params_of("postgres://h/db?sslcert=/c&sslkey=/k");
    CHECK(param(some, "sslcert") == "/c");
    CHECK(param(some, "sslkey") == "/k");
    CHECK(param(some, "sslcertmode") == "allow");
  }

  SECTION("a root certificate is used only where sqlx verifies the server's") {
    // Below verify-ca sqlx accepts any certificate and never reads the root file. libpq verifies
    // whenever its root file exists, `~/.postgresql/root.crt` when it is given none, and under
    // `prefer` falls back to plaintext when that fails. Nothing can be below `/dev/null`.
    const std::vector<std::pair<std::string_view, std::optional<std::string>>> modes = {
        {"disable", "/dev/null/root.crt"}, {"allow", "/dev/null/root.crt"},
        {"prefer", "/dev/null/root.crt"},  {"require", "/dev/null/root.crt"},
        {"verify-ca", std::nullopt},       {"verify-full", std::nullopt},
    };
    for (const auto& [mode, without] : modes) {
      INFO(mode);
      const std::string url = "postgres://h/db?sslmode=" + std::string(mode);
      CHECK(param(params_of(url), "sslrootcert") == without);
      CHECK(param(params_of(url + "&sslrootcert=/r"), "sslrootcert") ==
            without.value_or(std::string("/r")));
    }
    CHECK(param(params_of("postgres://h/db"), "sslrootcert") == "/dev/null/root.crt");
    // libpq reads `system` as its own trust store; sqlx reads a file by that name.
    CHECK(param(params_of("postgres://h/db?sslmode=verify-full&sslrootcert=system"),
                "sslrootcert") == "./system");
  }

  SECTION("application_name") {
    CHECK(param(params_of("postgres://h/db"), "application_name") == std::nullopt);
    CHECK(param(params_of("postgres://h/db?application_name=a%20b"), "application_name") == "a b");
  }

  SECTION("libpq's built-in defaults, so that its environment is not read a second time") {
    const auto params = params_of("postgres://h/db");
    CHECK(param(params, "connect_timeout") == "0");
    CHECK(param(params, "target_session_attrs") == "any");
    CHECK(param(params, "load_balance_hosts") == "disable");
    CHECK(param(params, "channel_binding") == "prefer");
    CHECK(param(params, "sslnegotiation") == "postgres");
    CHECK(param(params, "sslcompression") == "0");
    CHECK(param(params, "sslsni") == "1");
    CHECK(param(params, "ssl_min_protocol_version") == "TLSv1.2");
    CHECK(param(params, "gssencmode") == "disable");
    CHECK(param(params, "krbsrvname") == "postgres");
    CHECK(param(params, "gssdelegation") == "0");
  }

  SECTION("no key twice, and no empty value but the service") {
    const auto params = params_of("postgres://u:p@h:6000/db?application_name=a&sslcert=/c");
    std::set<std::string> seen;
    for (const auto& [key, value] : params) {
      CHECK(seen.insert(key).second);
      if (key != "service") {
        INFO(key);
        CHECK(!value.empty());
      }
    }
  }
}

// libpq reads the environment for every keyword it is given no value for. Each keyword that has a
// `PG*` variable in libpq 18 is therefore accounted for here: given a value by `libpq_params`, or
// left to the process environment because sqlx reads the same variable.
TEST_CASE("options::libpq_env_keywords") {
  enum class Handling : std::uint8_t {
    // `libpq_params` always sets it: sqlx's value, or libpq's default.
    Always,
    // Set when sqlx has a value. sqlx reads the same variable, so with none libpq finds none.
    WhenSet,
    // No non-empty value is neutral for it (`service`: an empty value is "not given").
    Ruled,
  };
  const std::map<std::string, Handling, std::less<>> table = {
      {"service", Handling::Ruled},
      {"user", Handling::Always},
      {"password", Handling::WhenSet},
      {"passfile", Handling::Always},
      {"channel_binding", Handling::Always},
      {"connect_timeout", Handling::Always},
      {"dbname", Handling::Always},
      {"host", Handling::Always},
      {"hostaddr", Handling::Ruled},
      {"port", Handling::Always},
      {"client_encoding", Handling::Always},
      {"options", Handling::Always},
      {"application_name", Handling::WhenSet},
      {"sslmode", Handling::Always},
      {"sslnegotiation", Handling::Always},
      {"sslcompression", Handling::Always},
      {"sslcert", Handling::WhenSet},
      {"sslkey", Handling::WhenSet},
      {"sslcertmode", Handling::Always},
      // Under verify-ca and verify-full, `WhenSet`.
      {"sslrootcert", Handling::Always},
      {"sslcrl", Handling::Ruled},
      {"sslcrldir", Handling::Ruled},
      {"sslsni", Handling::Always},
      {"requirepeer", Handling::Ruled},
      {"require_auth", Handling::Ruled},
      {"min_protocol_version", Handling::Always},
      {"max_protocol_version", Handling::Always},
      {"ssl_min_protocol_version", Handling::Always},
      {"ssl_max_protocol_version", Handling::Always},
      {"gssencmode", Handling::Always},
      {"krbsrvname", Handling::Always},
      {"gsslib", Handling::Always},
      {"gssdelegation", Handling::Always},
      {"target_session_attrs", Handling::Always},
      {"load_balance_hosts", Handling::Always},
  };

  PQconninfoOption* defaults = PQconndefaults();
  REQUIRE(defaults != nullptr);
  std::set<std::string> with_env;
  for (const PQconninfoOption* option = defaults; option->keyword != nullptr; ++option) {
    if (option->envvar != nullptr) {
      with_env.insert(option->keyword);
    }
  }
  PQconninfoFree(defaults);

  // A keyword libpq gives an environment variable that this table lacks has no ruling yet.
  std::set<std::string> accounted;
  for (const auto& [keyword, handling] : table) {
    accounted.insert(keyword);
  }
  CHECK(with_env == accounted);

  // Every option sqlx can have a value for is set.
  const auto full = libpq_params(
      parsed("postgres://u:p@h:6000/db?application_name=a&sslcert=/c&sslkey=/k&sslrootcert=/r&"
             "options[x]=y"));
  const auto bare = libpq_params(parsed("postgres://h/db"));
  for (const auto& [keyword, handling] : table) {
    INFO(keyword);
    switch (handling) {
    case Handling::Always:
      CHECK(param(bare, keyword).value_or("").size() > 0);
      CHECK(param(full, keyword).value_or("").size() > 0);
      break;
    case Handling::WhenSet:
      CHECK(param(bare, keyword) == std::nullopt);
      CHECK(param(full, keyword).value_or("").size() > 0);
      break;
    case Handling::Ruled:
      CHECK(param(full, keyword).value_or("").empty());
      break;
    }
  }
}

namespace {

// A process environment variable set for the life of the guard; the value it had comes back.
class EnvGuard {
public:
  explicit EnvGuard(std::string name) : name_(std::move(name)) {
    if (const char* value = std::getenv(name_.c_str())) {
      saved_ = value;
    }
  }
  EnvGuard(const EnvGuard&) = delete;
  EnvGuard& operator=(const EnvGuard&) = delete;
  ~EnvGuard() {
    if (saved_) {
      setenv(name_.c_str(), saved_->c_str(), 1);
    } else {
      unsetenv(name_.c_str());
    }
  }
  void set(const std::string& value) const { setenv(name_.c_str(), value.c_str(), 1); }
  void unset() const { unsetenv(name_.c_str()); }

private:
  std::string name_;
  std::optional<std::string> saved_;
};

std::optional<std::string> process_env(const std::string& name) {
  const char* value = std::getenv(name.c_str());
  return value == nullptr ? std::nullopt : std::optional<std::string>(value);
}

// What `body` writes to file descriptor 2.
template <class Body> std::string captured_stderr(Body body) {
  std::fflush(stderr);
  std::FILE* file = std::tmpfile();
  REQUIRE(file != nullptr);
  const int saved = dup(2);
  REQUIRE(saved >= 0);
  dup2(fileno(file), 2);
  body();
  std::fflush(stderr);
  dup2(saved, 2);
  close(saved);
  std::fseek(file, 0, SEEK_SET);
  std::string text;
  std::array<char, 256> buffer{};
  while (const std::size_t count = std::fread(buffer.data(), 1, buffer.size(), file)) {
    text.append(buffer.data(), count);
  }
  std::fclose(file);
  return text;
}

std::string read_whole_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// `pg_split_opts` of the server: the arguments an `options` startup parameter becomes. A backslash
// makes the next character part of the argument, a space included.
std::vector<std::string> split_like_server(std::string_view text) {
  std::vector<std::string> arguments;
  for (std::size_t i = 0; i < text.size();) {
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])) != 0) {
      ++i;
    }
    if (i == text.size()) {
      break;
    }
    std::string argument;
    bool last_was_escape = false;
    for (; i < text.size(); ++i) {
      if (std::isspace(static_cast<unsigned char>(text[i])) != 0 && !last_was_escape) {
        break;
      }
      if (!last_was_escape && text[i] == '\\') {
        last_was_escape = true;
      } else {
        last_was_escape = false;
        argument.push_back(text[i]);
      }
    }
    arguments.push_back(std::move(argument));
  }
  return arguments;
}

} // namespace

// libpq looks the password file up while it processes its options, before it connects: a
// connection to a socket that is not there shows whether it complained about the file.
TEST_CASE("options::passfile_is_silent") {
  const EnvGuard password("PGPASSWORD");
  const EnvGuard service("PGSERVICE");
  password.unset();
  service.unset();
  const auto attempt = [](const std::string& passfile) {
    auto params = libpq_params(parsed("postgres://u@h/db"));
    for (auto& [key, value] : params) {
      if (key == "host") {
        value = "/nonexistent-eros-socket-dir";
      } else if (key == "passfile") {
        value = passfile;
      }
    }
    std::vector<const char*> keys;
    std::vector<const char*> values;
    for (const auto& [key, value] : params) {
      keys.push_back(key.c_str());
      values.push_back(value.c_str());
    }
    keys.push_back(nullptr);
    values.push_back(nullptr);
    return captured_stderr([&] {
      PGconn* connection = PQconnectdbParams(keys.data(), values.data(), 0);
      CHECK(PQstatus(connection) == CONNECTION_BAD);
      PQfinish(connection);
    });
  };
  // The control: this is the warning the value in `libpq_params` avoids.
  CHECK(attempt("/dev/null").contains("password file"));
  CHECK(attempt(required(param(libpq_params(parsed("postgres://u@h/db")), "passfile"))) == "");
}

// sqlx's `CertificateInput::from` takes an environment value that starts with `-----BEGIN` and
// ends with `-----`, white space aside, as the PEM text itself; libpq takes only file names.
TEST_CASE("options::inline_pem") {
  const std::string root = "-----BEGIN CERTIFICATE-----\nMIIBroot\n-----END CERTIFICATE-----\n";
  const std::string cert = "  -----BEGIN CERTIFICATE-----\nMIIBcert\n-----END CERTIFICATE-----  ";
  const std::string key = "-----BEGIN PRIVATE KEY-----\nMIIBkey\n-----END PRIVATE KEY-----";
  Vars vars = plain_vars();
  vars["PGSSLROOTCERT"] = root;
  vars["PGSSLCERT"] = cert;
  vars["PGSSLKEY"] = key;

  SECTION("each becomes a private file that holds exactly those bytes") {
    const auto opts = parsed("postgres://h/db?sslmode=verify-ca", vars);
    REQUIRE(opts.ssl_root_cert.has_value());
    REQUIRE(opts.ssl_client_cert.has_value());
    REQUIRE(opts.ssl_client_key.has_value());
    CHECK(read_whole_file(required(opts.ssl_root_cert)) == root);
    CHECK(read_whole_file(required(opts.ssl_client_cert)) == cert);
    CHECK(read_whole_file(required(opts.ssl_client_key)) == key);
    const std::filesystem::path temp = std::filesystem::temp_directory_path();
    for (const std::string& path : {
             required(opts.ssl_root_cert),
             required(opts.ssl_client_cert),
             required(opts.ssl_client_key),
         }) {
      struct stat info{};
      REQUIRE(stat(path.c_str(), &info) == 0);
      CHECK((info.st_mode & 0777U) == 0600U);
      CHECK(std::filesystem::equivalent(std::filesystem::path(path).parent_path(), temp));
    }
    // libpq is given the file names.
    const auto params = libpq_params(opts);
    CHECK(param(params, "sslrootcert") == opts.ssl_root_cert);
    CHECK(param(params, "sslcert") == opts.ssl_client_cert);
    CHECK(param(params, "sslkey") == opts.ssl_client_key);
    CHECK(param(params, "sslcertmode") == "allow");
  }
  SECTION("one file per distinct content, for the life of the process") {
    const auto first = parsed("postgres://h/db", vars);
    const auto second = parsed("postgres://h/other", vars);
    CHECK(first.ssl_root_cert == second.ssl_root_cert);
    CHECK(first.ssl_client_cert == second.ssl_client_cert);
    CHECK(first.ssl_root_cert != first.ssl_client_cert);
    CHECK(first.ssl_client_cert != first.ssl_client_key);
    Vars other = vars;
    other["PGSSLROOTCERT"] = "-----BEGIN CERTIFICATE-----\nOTHER\n-----END CERTIFICATE-----";
    CHECK(parsed("postgres://h/db", other).ssl_root_cert != first.ssl_root_cert);
  }
  SECTION("a value that is not PEM stays a file name") {
    Vars names = plain_vars();
    names["PGSSLROOTCERT"] = "/etc/root.crt";
    // It starts like PEM but does not end like it.
    names["PGSSLKEY"] = "-----BEGIN PRIVATE KEY-----x-----END PRIVATE KEY----- trailing";
    const auto opts = parsed("postgres://h/db", names);
    CHECK(opts.ssl_root_cert == "/etc/root.crt");
    CHECK(opts.ssl_client_key == "-----BEGIN PRIVATE KEY-----x-----END PRIVATE KEY----- trailing");
  }
  SECTION("a URL value is always a file name, as sqlx's `ssl_root_cert(path)` makes it") {
    const auto opts = parsed(
        "postgres://h/db?sslrootcert=-----BEGIN%20CERTIFICATE-----x-----END%20CERTIFICATE-----");
    CHECK(opts.ssl_root_cert == "-----BEGIN CERTIFICATE-----x-----END CERTIFICATE-----");
  }
  SECTION("a URL value beats the environment, and no file is written for the one it beats") {
    const auto opts = parsed("postgres://h/db?sslrootcert=/url/root.crt", vars);
    CHECK(opts.ssl_root_cert == "/url/root.crt");
    CHECK(read_whole_file(required(opts.ssl_client_cert)) == cert);
  }
}

// A caller that is about to end the process without running static destructors removes the files
// itself.
TEST_CASE("options::remove_pem_files") {
  const std::string text = "-----BEGIN CERTIFICATE-----\nMIIBremove\n-----END CERTIFICATE-----";
  Vars vars = plain_vars();
  vars["PGSSLROOTCERT"] = text;
  const auto before = parsed("postgres://h/db", vars);
  const std::string path = required(before.ssl_root_cert);
  REQUIRE(std::filesystem::exists(path));

  remove_pem_files();
  CHECK_FALSE(std::filesystem::exists(path));

  // The next parse writes the text again rather than naming the file that is gone.
  const auto after = parsed("postgres://h/db", vars);
  CHECK(read_whole_file(required(after.ssl_root_cert)) == text);
  remove_pem_files();
  CHECK_FALSE(std::filesystem::exists(required(after.ssl_root_cert)));
}

TEST_CASE("options::clear_libpq_environment") {
  // The variables sqlx 0.8.6 reads, which `parse_url` still needs.
  const std::set<std::string> sqlx_reads = {
      "PGHOST",     "PGHOSTADDR", "PGPORT",        "PGDATABASE", "PGUSER",
      "PGPASSWORD", "PGPASSFILE", "PGOPTIONS",     "PGAPPNAME",  "PGSSLMODE",
      "PGSSLCERT",  "PGSSLKEY",   "PGSSLROOTCERT",
  };
  // Every variable libpq 18 reads: the ones tied to a keyword, and the ones that are not.
  std::set<std::string> libpq_reads = {
      "PGDATESTYLE",  "PGTZ",        "PGGEQO",       "PGSERVICEFILE",
      "PGSYSCONFDIR", "PGLOCALEDIR", "PGREQUIRESSL",
  };
  PQconninfoOption* defaults = PQconndefaults();
  REQUIRE(defaults != nullptr);
  for (const PQconninfoOption* option = defaults; option->keyword != nullptr; ++option) {
    if (option->envvar != nullptr) {
      libpq_reads.insert(option->envvar);
    }
  }
  PQconninfoFree(defaults);
  for (const std::string& name : sqlx_reads) {
    CHECK(libpq_reads.contains(name));
  }

  std::vector<std::unique_ptr<EnvGuard>> guards;
  for (const std::string& name : libpq_reads) {
    guards.push_back(std::make_unique<EnvGuard>(name));
    guards.back()->set("value");
  }
  clear_libpq_environment();
  for (const std::string& name : libpq_reads) {
    INFO(name);
    if (sqlx_reads.contains(name)) {
      CHECK(process_env(name) == "value");
    } else {
      CHECK(process_env(name) == std::nullopt);
    }
  }
  CHECK(process_env("PGTZ") == std::nullopt);
  CHECK(process_env("PGHOST") == "value");
}

// sqlx reads its variables, and libpq reads none: an empty or missing keyword falls back on
// nothing.
TEST_CASE("options::take_environment") {
  const std::set<std::string> sqlx_reads = {
      "PGHOST",     "PGHOSTADDR", "PGPORT",        "PGDATABASE", "PGUSER",
      "PGPASSWORD", "PGPASSFILE", "PGOPTIONS",     "PGAPPNAME",  "PGSSLMODE",
      "PGSSLCERT",  "PGSSLKEY",   "PGSSLROOTCERT",
  };
  std::set<std::string> libpq_reads = {"PGDATESTYLE", "PGTZ", "PGGEQO"};
  PQconninfoOption* before = PQconndefaults();
  REQUIRE(before != nullptr);
  for (const PQconninfoOption* option = before; option->keyword != nullptr; ++option) {
    if (option->envvar != nullptr) {
      libpq_reads.insert(option->envvar);
    }
  }
  PQconninfoFree(before);

  std::vector<std::unique_ptr<EnvGuard>> guards;
  for (const std::string& name : libpq_reads) {
    guards.push_back(std::make_unique<EnvGuard>(name));
    guards.back()->set("value");
  }
  guards.push_back(std::make_unique<EnvGuard>("EROS_TAKE_ENVIRONMENT_OTHER"));
  guards.back()->set("other");

  const EnvLookup env = take_environment();
  for (const std::string& name : libpq_reads) {
    INFO(name);
    CHECK(process_env(name) == std::nullopt);
    CHECK(env(name) ==
          (sqlx_reads.contains(name) ? std::optional<std::string>("value") : std::nullopt));
  }
  // Every other name is read from the process, at the time of the lookup.
  CHECK(env("EROS_TAKE_ENVIRONMENT_OTHER") == "other");
  guards.back()->set("later");
  CHECK(env("EROS_TAKE_ENVIRONMENT_OTHER") == "later");

  // What libpq would fill in for a keyword left out: nothing from the environment.
  PQconninfoOption* after = PQconndefaults();
  REQUIRE(after != nullptr);
  for (const PQconninfoOption* option = after; option->keyword != nullptr; ++option) {
    const std::string_view keyword = option->keyword;
    if (keyword == "password" || keyword == "application_name" || keyword == "sslcert" ||
        keyword == "sslkey" || keyword == "sslrootcert" || keyword == "dbname" ||
        keyword == "hostaddr" || keyword == "service") {
      INFO(keyword);
      CHECK(option->val == nullptr);
    }
  }
  PQconninfoFree(after);
}

// The server applies the `options` startup parameter as arguments, a backslash escaping the next
// character. A backslash that the user's text leaves at its end escapes nothing there; with the
// settings of `libpq_params` after it, it would escape their separator.
TEST_CASE("options::libpq_options_trailing_backslash") {
  const std::vector<std::string> fixed = {
      "-c", "DateStyle=ISO, MDY", "-c", "TimeZone=UTC", "-c", "extra_float_digits=2",
  };
  for (const std::string user : {
           "",
           "-c a=b",
           R"(-c a=b\)",
           R"(-c a=b\\)",
           R"(-c a=b\\\)",
           R"(-c a=b\ )",
           R"(-c x=y -c a=b\)",
           R"(-c a=b\ \)",
       }) {
    INFO(user);
    ConnectOptions opts = parsed("postgres://u@h/db");
    opts.options = user;
    const auto composed = param(libpq_params(opts), "options");
    REQUIRE(composed.has_value());
    // What the server makes of the user's text alone, then the fixed settings.
    std::vector<std::string> want = split_like_server(user);
    want.insert(want.end(), fixed.begin(), fixed.end());
    CHECK(split_like_server(required(composed)) == want);
  }
  // Alone, a backslash is an empty argument, which the server refuses; the settings stay.
  ConnectOptions opts = parsed("postgres://u@h/db");
  opts.options = "\\";
  CHECK(split_like_server(required(param(libpq_params(opts), "options"))) == fixed);
}
