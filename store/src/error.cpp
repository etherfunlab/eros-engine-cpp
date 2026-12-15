// SPDX-License-Identifier: MIT
#include "eros/store/error.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace eros::store {

std::string to_string(const Error& error) {
  const std::string& message = error.message;
  switch (error.kind) {
  case ErrorKind::Configuration:
    return "error with configuration: " + message;
  case ErrorKind::InvalidArgument:
    return message;
  case ErrorKind::Database:
    return "error returned from database: " + message;
  case ErrorKind::Io:
    return "error communicating with database: " + message;
  case ErrorKind::Tls:
    return "error occurred while attempting to establish a TLS connection: " + message;
  case ErrorKind::Protocol:
    return "encountered unexpected or invalid data: " + message;
  case ErrorKind::RowNotFound:
    return "no rows returned by a query that expected to return at least one row";
  case ErrorKind::TypeNotFound:
    return "type named " + message + " not found";
  case ErrorKind::ColumnIndexOutOfBounds:
    return "column index out of bounds: " + message;
  case ErrorKind::ColumnNotFound:
    return "no column found for name: " + message;
  case ErrorKind::ColumnDecode:
    return "error occurred while decoding column " + message;
  case ErrorKind::Encode:
    return "error occurred while encoding a value: " + message;
  case ErrorKind::Decode:
    return "error occurred while decoding: " + message;
  case ErrorKind::AnyDriverError:
    return "error in Any driver mapping: " + message;
  case ErrorKind::PoolTimedOut:
    return "pool timed out while waiting for an open connection";
  case ErrorKind::PoolClosed:
    return "attempted to acquire a connection on a closed pool";
  case ErrorKind::WorkerCrashed:
    return "attempted to communicate with a crashed background worker";
  case ErrorKind::Migrate:
    return message;
  case ErrorKind::InvalidSavePointStatement:
    return "attempted to call begin_with at non-zero transaction depth";
  case ErrorKind::BeginFailed:
    return "got unexpected connection status after attempting to begin transaction";
  }
  return message;
}

namespace {

// The decode error of `ColumnDecode`'s `{index}: {source}`, after an index written as
// `{index:?}`: a number, or a string in quotes with `\` escapes.
std::string column_decode_source(const std::string& message) {
  std::size_t end = 0;
  if (message.starts_with('"')) {
    end = 1;
    while (end < message.size() && message[end] != '"') {
      end += message[end] == '\\' ? 2 : 1;
    }
    ++end;
  } else {
    end = message.find(':');
  }
  return end < message.size() ? message.substr(std::min(end + 2, message.size())) : std::string{};
}

} // namespace

std::vector<std::string> error_chain(const Error& error) {
  std::vector<std::string> chain{to_string(error)};
  switch (error.kind) {
  case ErrorKind::Configuration: {
    // A message that is itself a `Configuration` error's text came from `Error::config` wrapping
    // that error, which is then a link of its own.
    constexpr std::string_view prefix = "error with configuration: ";
    std::string_view source = error.message;
    chain.emplace_back(source);
    while (source.starts_with(prefix)) {
      source.remove_prefix(prefix.size());
      chain.emplace_back(source);
    }
    break;
  }
  case ErrorKind::Database:
  case ErrorKind::Io:
  case ErrorKind::Tls:
  case ErrorKind::Encode:
  case ErrorKind::Decode:
  case ErrorKind::AnyDriverError:
  case ErrorKind::Migrate:
    chain.push_back(error.message);
    break;
  case ErrorKind::ColumnDecode:
    chain.push_back(column_decode_source(error.message));
    break;
  default:
    break;
  }
  return chain;
}

} // namespace eros::store
