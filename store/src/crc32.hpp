// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <string_view>

namespace eros::store::detail {

// CRC-32/ISO-HDLC, the CRC of zlib and of the `crc` crate's `CRC_32_ISO_HDLC`.
std::uint32_t crc32_iso_hdlc(std::string_view bytes);

} // namespace eros::store::detail
