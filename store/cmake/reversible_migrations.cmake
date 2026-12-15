# SPDX-License-Identifier: MIT
# sqlx reads `<version>_<description>.up.sql` and `.down.sql` as the two halves of a reversible
# migration and runs only the `.up.sql`; the embedding takes every file as a forward migration.
# Upstream has none, so one appearing after an UPSTREAM bump stops the build here, naming the file,
# before a down migration could run. Only a name the embedding would take counts: one with a `_`
# after its version; any other is no migration to sqlx or to the embedding, and is ignored.
function(eros_refuse_reversible_migrations)
  foreach(path IN LISTS ARGN)
    get_filename_component(file_name "${path}" NAME)
    string(FIND "${file_name}" "_" underscore)
    if(underscore GREATER_EQUAL 0 AND file_name MATCHES "\\.(up|down)\\.sql$")
      message(FATAL_ERROR "migration ${file_name}: a reversible migration (.up.sql / .down.sql), "
        "which sqlx runs only in its up direction; the embedding has no support for them")
    endif()
  endforeach()
endfunction()
