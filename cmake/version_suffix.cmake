# SPDX-License-Identifier: MIT
# What a release tag has after the version in UPSTREAM: `-N` for a fix release, `-dev.N` for a
# pre-release. The release workflow passes it; any other build leaves it empty.
set(EROS_VERSION_SUFFIX "" CACHE STRING "Release suffix after the version in UPSTREAM: -N or -dev.N")
if(NOT "${EROS_VERSION_SUFFIX}" MATCHES "^(-[0-9]+|-dev\\.[0-9]+)?$")
  message(FATAL_ERROR "EROS_VERSION_SUFFIX must be empty, -N or -dev.N, not '${EROS_VERSION_SUFFIX}'")
endif()
