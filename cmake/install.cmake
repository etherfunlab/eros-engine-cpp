# SPDX-License-Identifier: MIT
# What a release holds beside the executable: licences, those of the libraries linked into it
# included, and the example configuration, personas and migrations.
include(GNUInstallDirs)
install(TARGETS eros-engine-cpp)
install(FILES LICENSE NOTICE DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(DIRECTORY LICENSES DESTINATION "${CMAKE_INSTALL_DOCDIR}")
file(GLOB copyrights "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/*/copyright")
foreach(copyright IN LISTS copyrights)
  cmake_path(GET copyright PARENT_PATH port)
  cmake_path(GET port FILENAME port)
  install(FILES "${copyright}" DESTINATION "${CMAKE_INSTALL_DOCDIR}/LICENSES/dependencies"
    RENAME "${port}.txt")
endforeach()
install(DIRECTORY carried/examples/ carried/crates/eros-engine-store/migrations
  DESTINATION "${CMAKE_INSTALL_DATADIR}/eros-engine-cpp")
