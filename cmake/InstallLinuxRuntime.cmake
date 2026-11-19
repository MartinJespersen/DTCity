# Inspect build outputs while their original library search paths are available.
# System libraries and graphics drivers remain supplied by the destination OS.
file(GET_RUNTIME_DEPENDENCIES
  EXECUTABLES ${runtime_executables}
  RESOLVED_DEPENDENCIES_VAR runtime_libraries
  POST_EXCLUDE_REGEXES "^/(usr/)?lib(32|64)?/"
)

if(runtime_libraries)
  find_program(runtime_patchelf patchelf REQUIRED)
  set(runtime_library_dir "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/lib")
  foreach(runtime_library IN LISTS runtime_libraries)
    file(INSTALL "${runtime_library}" DESTINATION "${runtime_library_dir}"
         TYPE SHARED_LIBRARY FOLLOW_SYMLINK_CHAIN)

    # Rewrite only the installed copy, including dependencies of shared libraries.
    get_filename_component(runtime_library_name "${runtime_library}" NAME)
    file(REAL_PATH "${runtime_library_dir}/${runtime_library_name}" installed_library)
    execute_process(
      COMMAND "${runtime_patchelf}" --set-rpath "$ORIGIN" "${installed_library}"
      COMMAND_ERROR_IS_FATAL ANY
    )
  endforeach()
endif()
