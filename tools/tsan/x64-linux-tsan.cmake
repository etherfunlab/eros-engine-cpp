# SPDX-License-Identifier: MIT
# x64-linux with every library built under ThreadSanitizer. A library without it hides the locks
# and atomics it takes, and what they order is then reported as a race.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
# The preset's build type is not Debug, for which vcpkg would look for debug libraries.
set(VCPKG_BUILD_TYPE release)
set(VCPKG_C_FLAGS "-fsanitize=thread -fno-omit-frame-pointer -g1")
set(VCPKG_CXX_FLAGS "-fsanitize=thread -fno-omit-frame-pointer -g1")
set(VCPKG_LINKER_FLAGS "-fsanitize=thread")
