// SPDX-License-Identifier: MIT
#include "eros/store/error.hpp"

#include <string>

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

} // namespace eros::store
