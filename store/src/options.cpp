// SPDX-License-Identifier: MIT
#include "eros/store/options.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/text.hpp"
#include "options_internal.hpp"

#include <ada.h>

#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace eros::store {

namespace {

constexpr std::uint64_t kMaxPort = std::numeric_limits<std::uint16_t>::max();

std::unexpected<Error> config_failure(std::string message) {
  return std::unexpected(Error{.kind = ErrorKind::Configuration, .message = std::move(message)});
}

// The text of `Error::Configuration` wrapping `inner`, itself a `Configuration` error: sqlx's
// `Error::config` wraps whatever it is given, so the prefix shows twice.
std::string wrapped_configuration(std::string_view inner) {
  return "error with configuration: " + std::string(inner);
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

// `percent_decode_str(text)`: `%XX` becomes a byte; a `%` not followed by two hex digits stays.
std::string percent_decode(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && hex_value(text[i + 1]) >= 0 &&
        hex_value(text[i + 2]) >= 0) {
      out.push_back(static_cast<char>((hex_value(text[i + 1]) * 16) + hex_value(text[i + 2])));
      i += 2;
    } else {
      out.push_back(text[i]);
    }
  }
  return out;
}

// `PercentDecode::decode_utf8`: the bytes as text, or the Display of `str::Utf8Error`.
std::expected<std::string, Error> decode_utf8(std::string bytes) {
  const auto at = [&bytes](std::size_t i) {
    return i < bytes.size() ? static_cast<unsigned char>(bytes[i]) : 0U;
  };
  const auto in = [](unsigned b, unsigned low, unsigned high) { return b >= low && b <= high; };
  const auto invalid = [](std::size_t index, std::size_t length) {
    return config_failure("invalid utf-8 sequence of " + std::to_string(length) +
                          " bytes from index " + std::to_string(index));
  };
  const auto incomplete = [](std::size_t index) {
    return config_failure("incomplete utf-8 byte sequence from index " + std::to_string(index));
  };
  for (std::size_t i = 0; i < bytes.size();) {
    const unsigned lead = at(i);
    if (lead < 0x80U) {
      ++i;
      continue;
    }
    // The bytes of the sequence after the lead: how many, and the range of the first.
    std::size_t width = 0;
    unsigned low = 0x80U;
    unsigned high = 0xBFU;
    if (in(lead, 0xC2U, 0xDFU)) {
      width = 2;
    } else if (in(lead, 0xE0U, 0xEFU)) {
      width = 3;
      low = lead == 0xE0U ? 0xA0U : 0x80U;
      high = lead == 0xEDU ? 0x9FU : 0xBFU;
    } else if (in(lead, 0xF0U, 0xF4U)) {
      width = 4;
      low = lead == 0xF0U ? 0x90U : 0x80U;
      high = lead == 0xF4U ? 0x8FU : 0xBFU;
    } else {
      return invalid(i, 1);
    }
    for (std::size_t k = 1; k < width; ++k) {
      if (i + k >= bytes.size()) {
        return incomplete(i);
      }
      if (!in(at(i + k), k == 1 ? low : 0x80U, k == 1 ? high : 0xBFU)) {
        return invalid(i, k);
      }
    }
    i += width;
  }
  return bytes;
}

// `str::parse::<uN>()` for an `N`-bit type whose maximum is `max`: the number, or the Display of
// `ParseIntError`.
std::expected<std::uint64_t, std::string> parse_unsigned(std::string_view text, std::uint64_t max) {
  if (text.empty()) {
    return std::unexpected("cannot parse integer from empty string");
  }
  if (text == "+" || text == "-") {
    return std::unexpected("invalid digit found in string");
  }
  if (text.front() == '+') {
    text.remove_prefix(1);
  }
  std::uint64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return std::unexpected("invalid digit found in string");
    }
    const auto digit = static_cast<std::uint64_t>(c - '0');
    if (value > (max - digit) / 10) {
      return std::unexpected("number too large to fit in target type");
    }
    value = (value * 10) + digit;
  }
  return value;
}

std::expected<std::uint16_t, std::string> parse_port(std::string_view text) {
  const auto value = parse_unsigned(text, kMaxPort);
  if (!value) {
    return std::unexpected(value.error());
  }
  return static_cast<std::uint16_t>(*value);
}

// `str::parse::<IpAddr>()`, as `core::net::parser` reads it: an IPv4 address with no leading zeros,
// or an IPv6 address with an optional trailing IPv4 part, and nothing else, a zone included.
class IpParser {
public:
  explicit IpParser(std::string_view text) : text_(text) {}

  bool parse() {
    if (read_ipv4()) {
      return pos_ == text_.size();
    }
    return read_ipv6() && pos_ == text_.size();
  }

private:
  // Runs `read`; a failure puts the position back.
  template <class Read> bool atomically(Read read) {
    const std::size_t saved = pos_;
    if (read()) {
      return true;
    }
    pos_ = saved;
    return false;
  }

  bool read_char(char expected) {
    if (pos_ < text_.size() && text_[pos_] == expected) {
      ++pos_;
      return true;
    }
    return false;
  }

  // `read_separator`: `separator` first unless this is the first item, then `read`.
  template <class Read> bool read_item(char separator, std::size_t index, Read read) {
    return atomically([&] { return (index == 0 || read_char(separator)) && read(); });
  }

  // `read_number`: 1 to `max_digits` digits, no more than `max_value`; a leading zero only when
  // `allow_zero_prefix` or when it is the only digit.
  bool read_number(unsigned radix, std::size_t max_digits, bool allow_zero_prefix,
                   std::uint32_t max_value) {
    return atomically([&] {
      const bool leading_zero = pos_ < text_.size() && text_[pos_] == '0';
      std::uint32_t value = 0;
      std::size_t digits = 0;
      while (pos_ < text_.size()) {
        const int digit = hex_value(text_[pos_]);
        if (digit < 0 || std::cmp_greater_equal(digit, radix)) {
          break;
        }
        value = (value * radix) + static_cast<std::uint32_t>(digit);
        ++pos_;
        if (value > max_value || ++digits > max_digits) {
          return false;
        }
      }
      return digits != 0 && (allow_zero_prefix || !leading_zero || digits == 1);
    });
  }

  bool read_ipv4() {
    return atomically([&] {
      for (std::size_t i = 0; i < 4; ++i) {
        if (!read_item('.', i, [&] { return read_number(10, 3, false, 255); })) {
          return false;
        }
      }
      return true;
    });
  }

  // `read_groups`: up to `limit` colon-separated groups, the last two possibly an IPv4 address.
  // The number of groups read, and whether it ended in an IPv4 address.
  std::pair<std::size_t, bool> read_groups(std::size_t limit) {
    for (std::size_t i = 0; i < limit; ++i) {
      if (i + 1 < limit && read_item(':', i, [&] { return read_ipv4(); })) {
        return {i + 2, true};
      }
      if (!read_item(':', i, [&] { return read_number(16, 4, true, 0xFFFF); })) {
        return {i, false};
      }
    }
    return {limit, false};
  }

  bool read_ipv6() {
    return atomically([&] {
      const auto [head_size, head_ipv4] = read_groups(8);
      if (head_size == 8) {
        return true;
      }
      // An IPv4 part is not allowed before `::`.
      if (head_ipv4 || !read_char(':') || !read_char(':')) {
        return false;
      }
      // The `::` stands for at least one group.
      read_groups(8 - (head_size + 1));
      return true;
    });
  }

  std::string_view text_;
  std::size_t pos_ = 0;
};

bool is_ip_address(std::string_view text) { return IpParser(text).parse(); }

std::string lower_ascii(std::string_view text) {
  std::string out(text);
  std::ranges::transform(out, out.begin(), [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
  });
  return out;
}

// `PgSslMode::from_str`.
std::expected<SslMode, std::string> parse_ssl_mode(std::string_view text) {
  const std::string lower = lower_ascii(text);
  if (lower == "disable") {
    return SslMode::Disable;
  }
  if (lower == "allow") {
    return SslMode::Allow;
  }
  if (lower == "prefer") {
    return SslMode::Prefer;
  }
  if (lower == "require") {
    return SslMode::Require;
  }
  if (lower == "verify-ca") {
    return SslMode::VerifyCa;
  }
  if (lower == "verify-full") {
    return SslMode::VerifyFull;
  }
  return std::unexpected(
      wrapped_configuration("unknown value " + core::json::debug_str(text) + " for `ssl_mode`"));
}

// `whoami::username()`.
std::string os_username() {
  std::array<char, 16384> buffer{};
  passwd entry{};
  passwd* found = nullptr;
  if (getpwuid_r(geteuid(), &entry, buffer.data(), buffer.size(), &found) != 0 ||
      found == nullptr || entry.pw_name == nullptr) {
    return "unknown";
  }
  const std::string_view name = entry.pw_name;
  return core::is_valid_utf8(name) ? std::string(name) : "unknown";
}

// `home::home_dir()`: `$HOME` when it is not empty, else the home directory of the user.
std::optional<std::filesystem::path> home_dir(const EnvLookup& env) {
  if (const auto home = env("HOME"); home && !home->empty()) {
    return std::filesystem::path(*home);
  }
  std::array<char, 16384> buffer{};
  passwd entry{};
  passwd* found = nullptr;
  if (getpwuid_r(getuid(), &entry, buffer.data(), buffer.size(), &found) != 0 || found == nullptr ||
      entry.pw_dir == nullptr) {
    return std::nullopt;
  }
  return std::filesystem::path(entry.pw_dir);
}

// `default_host`: the first directory that holds the server's socket, or `localhost`.
std::string default_host(std::uint16_t port) {
  const std::string socket = ".s.PGSQL." + std::to_string(port);
  for (const std::string_view candidate : {"/var/run/postgresql", "/private/tmp", "/tmp"}) {
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::path(candidate) / socket, ec)) {
      return std::string(candidate);
    }
  }
  return "localhost";
}

// `pgpass::load_password_from_file`.
std::optional<std::string> load_password_from_file(const std::filesystem::path& path,
                                                   std::string_view host, std::uint16_t port,
                                                   std::string_view username,
                                                   std::optional<std::string_view> database) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return std::nullopt;
  }
  bool trusted = true;
#ifdef __linux__
  // sqlx checks the permissions on Linux only, of the file opened (`File::metadata`), whatever the
  // path names by now.
  struct stat info{};
  trusted = ::fstat(fd, &info) == 0 && (info.st_mode & 077U) == 0;
#endif
  // `read_line` stops at the first error; what was read before it is still searched.
  std::string contents;
  std::array<char, 4096> buffer{};
  while (trusted) {
    const ssize_t count = ::read(fd, buffer.data(), buffer.size());
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      break;
    }
    contents.append(buffer.data(), static_cast<std::size_t>(count));
  }
  ::close(fd);
  if (!trusted) {
    return std::nullopt;
  }
  return detail::load_password_from_reader(contents, host, port, username, database);
}

// `pgpass::load_password`: the file `PGPASSFILE` names, then `~/.pgpass`.
std::optional<std::string> load_password(const EnvLookup& env, std::string_view host,
                                         std::uint16_t port, std::string_view username,
                                         std::optional<std::string_view> database) {
  if (const auto custom = env("PGPASSFILE")) {
    if (auto password = load_password_from_file(std::filesystem::path(*custom), host, port,
                                                username, database)) {
      return password;
    }
  }
  const auto home = home_dir(env);
  if (!home) {
    return std::nullopt;
  }
  return load_password_from_file(*home / ".pgpass", host, port, username, database);
}

// `CertificateInput::from(String)` takes a value as PEM text when, trimmed, it starts with
// `-----BEGIN` and ends with `-----`; anything else is a file name.
bool is_inline_pem(std::string_view value) {
  const std::string_view trimmed = core::trim_end_matches(
      core::trim_start_matches(value, core::is_whitespace), core::is_whitespace);
  return trimmed.starts_with("-----BEGIN") && trimmed.ends_with("-----");
}

// libpq reads certificates and keys from files only. The PEM text of an environment variable is
// written to a private file, one per distinct text; the files are removed when the process ends, or
// by `remove_pem_files`.
class PemFiles {
public:
  static PemFiles& instance() {
    static PemFiles files;
    return files;
  }
  PemFiles(const PemFiles&) = delete;
  PemFiles& operator=(const PemFiles&) = delete;
  ~PemFiles() { remove_all(); }

  // Removes every file; the next `path_for` writes a new one.
  void remove_all() {
    const std::scoped_lock lock(mutex_);
    for (const auto& [text, path] : paths_) {
      unlink(path.c_str());
    }
    paths_.clear();
  }

  // The path of a file that holds exactly `text`; the reason it cannot be made, when it cannot.
  std::expected<std::string, std::string> path_for(const std::string& text) {
    const std::scoped_lock lock(mutex_);
    if (const auto found = paths_.find(text); found != paths_.end()) {
      return found->second;
    }
    std::error_code ec;
    const std::filesystem::path directory = std::filesystem::temp_directory_path(ec);
    if (ec) {
      return std::unexpected(ec.message());
    }
    std::string path = (directory / "eros-pg-XXXXXX").string();
    const int fd = mkstemp(path.data());
    if (fd < 0) {
      return std::unexpected(std::strerror(errno));
    }
    // mkstemp already makes the file readable by its owner only; say so.
    bool written = fchmod(fd, S_IRUSR | S_IWUSR) == 0;
    for (std::size_t done = 0; written && done < text.size();) {
      const ssize_t count = write(fd, text.data() + done, text.size() - done);
      written = count > 0;
      done += written ? static_cast<std::size_t>(count) : 0;
    }
    const int reason = errno;
    close(fd);
    if (!written) {
      unlink(path.c_str());
      return std::unexpected(std::strerror(reason));
    }
    return paths_.emplace(text, std::move(path)).first->second;
  }

private:
  PemFiles() = default;

  std::mutex mutex_;
  std::map<std::string, std::string> paths_;
};

// A certificate or key of the options, and whether the URL set it.
struct CertificateSlot {
  std::optional<std::string>& field;
  bool from_url;
  std::string_view variable;
};

// `PgConnectOptions::new_without_pgpass`. It reads each variable with `std::env::var(name).ok()`,
// for which a value that is not UTF-8 is unset.
ConnectOptions options_from_environment(const EnvLookup& process) {
  const auto env = [&process](std::string_view name) -> std::optional<std::string> {
    auto value = process(name);
    if (value && !core::is_valid_utf8(*value)) {
      return std::nullopt;
    }
    return value;
  };
  ConnectOptions options;
  if (const auto port = env("PGPORT")) {
    if (const auto parsed = parse_port(*port)) {
      options.port = *parsed;
    }
  }
  if (auto host = env("PGHOSTADDR")) {
    options.host = std::move(*host);
  } else if (auto fallback = env("PGHOST")) {
    options.host = std::move(*fallback);
  } else {
    options.host = default_host(options.port);
  }
  if (auto user = env("PGUSER")) {
    options.username = std::move(*user);
  } else {
    options.username = os_username();
  }
  options.database = env("PGDATABASE");
  options.password = env("PGPASSWORD");
  options.ssl_root_cert = env("PGSSLROOTCERT");
  options.ssl_client_cert = env("PGSSLCERT");
  options.ssl_client_key = env("PGSSLKEY");
  options.ssl_mode = SslMode::Prefer;
  if (const auto mode = env("PGSSLMODE")) {
    if (const auto parsed = parse_ssl_mode(*mode)) {
      options.ssl_mode = *parsed;
    }
  }
  options.application_name = env("PGAPPNAME");
  options.options = env("PGOPTIONS");
  return options;
}

// `PgConnectOptions::options([(key, value)])`.
void append_option(ConnectOptions& options, std::string_view key, std::string_view value) {
  if (!options.options) {
    options.options.emplace();
  }
  std::string& text = *options.options;
  if (!text.empty()) {
    text.push_back(' ');
  }
  text += "-c ";
  text += key;
  text.push_back('=');
  text += value;
}

// `url::form_urlencoded::parse`'s decoding of one name or value: `+` is a space, `%XX` a byte, and
// bytes that are not UTF-8 become U+FFFD.
std::string form_decode(std::string_view text) {
  std::string spaced(text);
  std::ranges::replace(spaced, '+', ' ');
  return core::from_utf8_lossy(percent_decode(spaced));
}

// `Url::query_pairs`.
std::vector<std::pair<std::string, std::string>> query_pairs(std::string_view query) {
  std::vector<std::pair<std::string, std::string>> pairs;
  while (!query.empty()) {
    const std::string_view segment = query.substr(0, query.find('&'));
    query.remove_prefix(std::min(segment.size() + 1, query.size()));
    if (segment.empty()) {
      continue;
    }
    const auto equals = segment.find('=');
    const std::string_view name = segment.substr(0, equals);
    const std::string_view value =
        equals == std::string_view::npos ? std::string_view{} : segment.substr(equals + 1);
    pairs.emplace_back(form_decode(name), form_decode(value));
  }
  return pairs;
}

// Why the `url` crate refuses `input`. ada says only that it does; the text of the crate's
// `ParseError` follows from the shape of the authority.
std::string url_failure_text(std::string_view input) {
  const auto is_alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
  const auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
  while (!input.empty() && static_cast<unsigned char>(input.front()) <= 0x20U) {
    input.remove_prefix(1);
  }
  std::size_t at = 0;
  if (!input.empty() && is_alpha(input.front())) {
    while (at < input.size() && (is_alpha(input[at]) || is_digit(input[at]) || input[at] == '+' ||
                                 input[at] == '-' || input[at] == '.')) {
      ++at;
    }
  }
  if (at == 0 || at >= input.size() || input[at] != ':') {
    return "relative URL without a base";
  }
  std::string_view authority = input.substr(at + 1);
  if (!authority.starts_with("//")) {
    return "empty host";
  }
  authority.remove_prefix(2);
  authority = authority.substr(0, authority.find_first_of("/?#"));
  if (const auto at_sign = authority.rfind('@'); at_sign != std::string_view::npos) {
    authority.remove_prefix(at_sign + 1);
  }
  std::string_view host = authority;
  std::string_view port;
  const bool bracketed = host.starts_with('[');
  if (bracketed) {
    const auto close = host.find(']');
    const std::string_view inner =
        close == std::string_view::npos ? std::string_view{} : host.substr(1, close - 1);
    if (!inner.contains(':') || !is_ip_address(inner)) {
      return "invalid IPv6 address";
    }
    port = host.substr(close + 1);
    host = host.substr(0, close + 1);
    if (!port.empty() && port.front() != ':') {
      return "invalid IPv6 address";
    }
    if (!port.empty()) {
      port.remove_prefix(1);
    }
  } else if (const auto colon = host.find(':'); colon != std::string_view::npos) {
    port = host.substr(colon + 1);
    host = host.substr(0, colon);
  }
  if (host.empty()) {
    return "empty host";
  }
  if (!bracketed && host.find_first_of(" \t\n\r#/<>?@[\\]^|") != std::string_view::npos) {
    return "invalid domain character";
  }
  if (!std::ranges::all_of(port, is_digit) || (!port.empty() && !parse_port(port))) {
    return "invalid port number";
  }
  return "invalid domain character";
}

} // namespace

namespace detail {

std::optional<std::string> find_next_field(std::string_view& line) {
  bool escaping = false;
  std::optional<std::string> escaped;
  std::size_t last_added = 0;
  for (std::size_t idx = 0; idx < line.size(); ++idx) {
    const char c = line[idx];
    if (c == ':' && !escaping) {
      const std::string_view field = line.substr(0, idx);
      line.remove_prefix(idx + 1);
      if (escaped) {
        escaped->append(field.substr(last_added));
        return escaped;
      }
      return std::string(field);
    }
    if (c == '\\') {
      if (!escaped) {
        escaped.emplace();
      }
      if (escaping) {
        escaped->push_back('\\');
      } else {
        escaped->append(line.substr(last_added, idx - last_added));
      }
      escaping = !escaping;
      last_added = idx + 1;
    } else {
      escaping = false;
    }
  }
  return std::nullopt;
}

namespace {

// `matches_next_field`: whether the next field of `line` is `*` or `value`.
bool matches_next_field(std::string_view& line, std::string_view value) {
  const auto field = find_next_field(line);
  return field && (*field == "*" || *field == value);
}

} // namespace

std::optional<std::string> load_password_from_line(std::string_view line, std::string_view host,
                                                   std::uint16_t port, std::string_view username,
                                                   std::optional<std::string_view> database) {
  const std::string_view trimmed = core::trim_start_matches(line, core::is_whitespace);
  if (trimmed.empty() || trimmed.front() == '#') {
    return std::nullopt;
  }
  // The fields are read from the line as it is, leading white space included.
  std::string_view rest = line;
  if (!matches_next_field(rest, host) || !matches_next_field(rest, std::to_string(port)) ||
      !matches_next_field(rest, database.value_or("")) || !matches_next_field(rest, username)) {
    return std::nullopt;
  }
  return std::string(rest);
}

std::optional<std::string> load_password_from_reader(std::string_view contents,
                                                     std::string_view host, std::uint16_t port,
                                                     std::string_view username,
                                                     std::optional<std::string_view> database) {
  while (!contents.empty()) {
    // `read_line`: up to and including the newline.
    const auto newline = contents.find('\n');
    std::string line(contents.substr(0, newline == std::string_view::npos ? newline : newline + 1));
    contents.remove_prefix(line.size());
    if (!core::is_valid_utf8(line)) {
      return std::nullopt;
    }
    if (line.starts_with('#')) {
      continue;
    }
    if (line.ends_with('\n')) {
      line.pop_back();
      if (line.ends_with('\r')) {
        line.pop_back();
      }
    }
    if (auto password = load_password_from_line(line, host, port, username, database)) {
      return password;
    }
  }
  return std::nullopt;
}

} // namespace detail

EnvLookup process_environment() {
  return [](std::string_view name) -> std::optional<std::string> {
    const char* value = std::getenv(std::string(name).c_str());
    if (value == nullptr) {
      return std::nullopt;
    }
    return std::string(value);
  };
}

std::expected<ConnectOptions, Error> parse_url(std::string_view url, const EnvLookup& env) {
  const auto parsed = ada::parse<ada::url_aggregator>(url);
  if (!parsed) {
    return config_failure(url_failure_text(url));
  }
  ConnectOptions options = options_from_environment(env);
  // A URL value is always a file name; only the environment's can be PEM text.
  bool root_from_url = false;
  bool cert_from_url = false;
  bool key_from_url = false;

  if (const std::string_view host = parsed->get_hostname(); !host.empty()) {
    const std::string decoded = percent_decode(host);
    if (decoded.front() == '/') {
      auto socket = decode_utf8(decoded);
      if (!socket) {
        return std::unexpected(std::move(socket.error()));
      }
      options.socket = std::move(*socket);
    } else {
      options.host = std::string(host);
    }
  }
  // ada has checked the port; an empty one means the URL has none.
  if (const auto port = parse_port(parsed->get_port())) {
    options.port = *port;
  }
  // The decoded text of a URL part, for the parts sqlx decodes.
  const auto decoded_part = [](std::string_view part) { return decode_utf8(percent_decode(part)); };
  if (const std::string_view username = parsed->get_username(); !username.empty()) {
    auto decoded = decoded_part(username);
    if (!decoded) {
      return std::unexpected(std::move(decoded.error()));
    }
    options.username = std::move(*decoded);
  }
  if (const std::string_view password = parsed->get_password(); !password.empty()) {
    auto decoded = decoded_part(password);
    if (!decoded) {
      return std::unexpected(std::move(decoded.error()));
    }
    options.password = std::move(*decoded);
  }
  std::string_view path = parsed->get_pathname();
  path.remove_prefix(std::min(path.find_first_not_of('/'), path.size()));
  if (!path.empty()) {
    auto decoded = decoded_part(path);
    if (!decoded) {
      return std::unexpected(std::move(decoded.error()));
    }
    options.database = std::move(*decoded);
  }

  std::string_view query = parsed->get_search();
  query.remove_prefix(std::min<std::size_t>(1, query.size()));
  for (const auto& [key, value] : query_pairs(query)) {
    if (key == "sslmode" || key == "ssl-mode") {
      const auto mode = parse_ssl_mode(value);
      if (!mode) {
        return config_failure(mode.error());
      }
      options.ssl_mode = *mode;
    } else if (key == "sslrootcert" || key == "ssl-root-cert" || key == "ssl-ca") {
      options.ssl_root_cert = value;
      root_from_url = true;
    } else if (key == "sslcert" || key == "ssl-cert") {
      options.ssl_client_cert = value;
      cert_from_url = true;
    } else if (key == "sslkey" || key == "ssl-key") {
      options.ssl_client_key = value;
      key_from_url = true;
    } else if (key == "statement-cache-capacity") {
      // sqlx keeps this as the capacity of its statement cache; the port has none, but still
      // refuses what sqlx refuses.
      if (const auto capacity = parse_unsigned(value, std::numeric_limits<std::uint64_t>::max());
          !capacity) {
        return config_failure(capacity.error());
      }
    } else if (key == "host") {
      if (value.starts_with('/')) {
        options.socket = value;
      } else {
        options.host = value;
      }
    } else if (key == "hostaddr") {
      if (!is_ip_address(value)) {
        return config_failure("invalid IP address syntax");
      }
      options.host = value;
    } else if (key == "port") {
      const auto port = parse_port(value);
      if (!port) {
        return config_failure(port.error());
      }
      options.port = *port;
    } else if (key == "dbname") {
      options.database = value;
    } else if (key == "user") {
      options.username = value;
    } else if (key == "password") {
      options.password = value;
    } else if (key == "application_name") {
      options.application_name = value;
    } else if (key == "options") {
      if (options.options) {
        options.options->push_back(' ');
        options.options->append(value);
      } else {
        options.options = value;
      }
    } else if (key.starts_with("options[")) {
      std::string_view name = std::string_view(key).substr(std::string_view("options[").size());
      if (name.ends_with(']')) {
        name.remove_suffix(1);
        append_option(options, name, value);
      }
    }
  }

  const std::array<CertificateSlot, 3> certificates{
      {
          {.field = options.ssl_root_cert, .from_url = root_from_url, .variable = "PGSSLROOTCERT"},
          {.field = options.ssl_client_cert, .from_url = cert_from_url, .variable = "PGSSLCERT"},
          {.field = options.ssl_client_key, .from_url = key_from_url, .variable = "PGSSLKEY"},
      },
  };
  for (const auto& [field, from_url, variable] : certificates) {
    if (from_url || !field || !is_inline_pem(*field)) {
      continue;
    }
    auto path = PemFiles::instance().path_for(*field);
    if (!path) {
      return config_failure("could not write the PEM text of " + std::string(variable) +
                            " to a file: " + path.error());
    }
    field = std::move(*path);
  }

  if (!options.password) {
    options.password = load_password(
        env, options.host, options.port, options.username,
        options.database ? std::optional<std::string_view>(*options.database) : std::nullopt);
  }
  return options;
}

std::vector<std::pair<std::string, std::string>> libpq_params(const ConnectOptions& options) {
  std::vector<std::pair<std::string, std::string>> params;
  const auto add = [&params](std::string_view key, std::string value) {
    params.emplace_back(std::string(key), std::move(value));
  };

  // sqlx connects to `socket/.s.PGSQL.port` for a socket directory, as libpq does for a host that
  // starts with `/`; for a name or address it trims the brackets of an IPv6 literal.
  if (options.socket) {
    add("host", *options.socket);
  } else if (options.host.starts_with('/')) {
    add("host", options.host);
  } else {
    std::string_view host = options.host;
    const auto is_bracket = [](char c) { return c == '[' || c == ']'; };
    while (!host.empty() && is_bracket(host.front())) {
      host.remove_prefix(1);
    }
    while (!host.empty() && is_bracket(host.back())) {
      host.remove_suffix(1);
    }
    add("host", std::string(host));
  }
  add("port", std::to_string(options.port));
  add("user", options.username);
  if (options.password && !options.password->empty()) {
    add("password", *options.password);
  }
  // Left out, sqlx sends no database and the server uses the user name.
  add("dbname",
      options.database && !options.database->empty() ? *options.database : options.username);

  // sqlx does not implement `allow`: it never asks for TLS, whatever the server wants.
  switch (options.ssl_mode) {
  case SslMode::Disable:
  case SslMode::Allow:
    add("sslmode", "disable");
    break;
  case SslMode::Prefer:
    add("sslmode", "prefer");
    break;
  case SslMode::Require:
    add("sslmode", "require");
    break;
  case SslMode::VerifyCa:
    add("sslmode", "verify-ca");
    break;
  case SslMode::VerifyFull:
    add("sslmode", "verify-full");
    break;
  }
  // Below verify-ca sqlx accepts any certificate and never reads the root file. libpq verifies the
  // chain whenever its root file exists, `~/.postgresql/root.crt` when it is given none, and under
  // `prefer` falls back to plaintext when that fails; a file that does not exist turns it off.
  // Nothing can be below `/dev/null`. libpq reads `system` as its own trust store, where sqlx reads
  // a file of that name.
  if (options.ssl_mode != SslMode::VerifyCa && options.ssl_mode != SslMode::VerifyFull) {
    add("sslrootcert", "/dev/null/root.crt");
  } else if (options.ssl_root_cert) {
    add("sslrootcert", *options.ssl_root_cert == "system" ? "./system" : *options.ssl_root_cert);
  }
  if (options.ssl_client_cert) {
    add("sslcert", *options.ssl_client_cert);
  }
  if (options.ssl_client_key) {
    add("sslkey", *options.ssl_client_key);
  }
  // sqlx sends a client certificate only when it is given one; libpq would otherwise look for
  // `~/.postgresql/postgresql.crt`.
  add("sslcertmode", options.ssl_client_cert ? "allow" : "disable");
  if (options.application_name && !options.application_name->empty()) {
    add("application_name", *options.application_name);
  }

  // sqlx sends these settings as startup parameters, which the server applies after the `-c`
  // switches of `options`. The user's switches come first so that they cannot override them.
  //
  // The server reads a backslash as escaping the character after it. One the user's text leaves at
  // its end escapes nothing there, but it would escape the space that follows it here, and join
  // the user's last argument to the first of ours. A run of backslashes pairs off from its start,
  // so an odd run leaves one over: drop it.
  std::string session;
  if (options.options) {
    std::string_view user = *options.options;
    const auto last_other = user.find_last_not_of('\\');
    const std::size_t run =
        last_other == std::string_view::npos ? user.size() : user.size() - last_other - 1;
    user.remove_suffix(run % 2);
    if (!user.empty()) {
      session = std::string(user) + " ";
    }
  }
  session += R"(-c DateStyle=ISO,\ MDY -c TimeZone=UTC -c extra_float_digits=2)";
  add("options", std::move(session));
  add("client_encoding", "UTF8");

  // sqlx reads the password file itself, in `parse_url`; libpq must not read it again. Nothing can
  // be below `/dev/null`, so the lookup fails quietly: libpq warns about a file that is not a
  // regular one, `/dev/null` itself included.
  add("passfile", "/dev/null/pgpass");
  // An empty value is "not given", and libpq then reads `PGSERVICE`; there is no neutral name.
  add("service", "");

  // libpq's built-in defaults, for every keyword that has an environment variable that sqlx does
  // not read: given a value, libpq does not look the variable up.
  add("channel_binding", "prefer");
  add("connect_timeout", "0");
  add("sslnegotiation", "postgres");
  add("sslcompression", "0");
  add("sslsni", "1");
  add("min_protocol_version", "3.0");
  add("max_protocol_version", "3.0");
  add("ssl_min_protocol_version", "TLSv1.2");
  add("ssl_max_protocol_version", "TLSv1.3");
  add("gssencmode", "disable");
  add("krbsrvname", "postgres");
  add("gsslib", "gssapi");
  add("gssdelegation", "0");
  add("target_session_attrs", "any");
  add("load_balance_hosts", "disable");
  return params;
}

EnvLookup take_environment() {
  // Every variable sqlx 0.8.6 reads: `PgConnectOptions::new_without_pgpass` and `pgpass`.
  static constexpr std::array<std::string_view, 13> kSqlxReads = {
      "PGPORT",        "PGHOSTADDR", "PGHOST",    "PGUSER",    "PGDATABASE",
      "PGPASSWORD",    "PGPASSFILE", "PGSSLMODE", "PGSSLCERT", "PGSSLKEY",
      "PGSSLROOTCERT", "PGAPPNAME",  "PGOPTIONS",
  };
  const EnvLookup process = process_environment();
  std::map<std::string, std::optional<std::string>, std::less<>> taken;
  for (const std::string_view name : kSqlxReads) {
    taken.emplace(name, process(name));
    unsetenv(std::string(name).c_str());
  }
  clear_libpq_environment();
  return [process, taken = std::move(taken)](std::string_view name) {
    const auto found = taken.find(name);
    return found == taken.end() ? process(name) : found->second;
  };
}

void remove_pem_files() { PemFiles::instance().remove_all(); }

void clear_libpq_environment() {
  // Every variable libpq 18 reads that sqlx 0.8.6 does not.
  static constexpr std::array<const char*, 29> kLibpqOnly = {
      "PGSERVICE",
      "PGSERVICEFILE",
      "PGSYSCONFDIR",
      "PGLOCALEDIR",
      "PGCONNECT_TIMEOUT",
      "PGCLIENTENCODING",
      "PGREQUIREAUTH",
      "PGCHANNELBINDING",
      "PGSSLNEGOTIATION",
      "PGREQUIRESSL",
      "PGSSLCOMPRESSION",
      "PGSSLCERTMODE",
      "PGSSLCRL",
      "PGSSLCRLDIR",
      "PGSSLSNI",
      "PGSSLMINPROTOCOLVERSION",
      "PGSSLMAXPROTOCOLVERSION",
      "PGREQUIREPEER",
      "PGGSSENCMODE",
      "PGKRBSRVNAME",
      "PGGSSLIB",
      "PGGSSDELEGATION",
      "PGTARGETSESSIONATTRS",
      "PGLOADBALANCEHOSTS",
      "PGMINPROTOCOLVERSION",
      "PGMAXPROTOCOLVERSION",
      "PGDATESTYLE",
      "PGTZ",
      "PGGEQO",
  };
  for (const char* name : kLibpqOnly) {
    unsetenv(name);
  }
}

} // namespace eros::store
