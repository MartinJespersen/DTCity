if(NOT IS_DIRECTORY "${bundle_dir}")
  message(FATAL_ERROR "Bundle directory does not exist: ${bundle_dir}")
endif()

set(executable_suffix "")
if(WIN32)
  set(executable_suffix ".exe")
endif()
foreach(required_file IN ITEMS
    "City${executable_suffix}" "Simulator${executable_suffix}"
    usage-guide.pdf simulator/scripts/import_playback_sqlite.py
    simulator/scripts/requirements.txt)
  if(NOT EXISTS "${bundle_dir}/${required_file}")
    message(FATAL_ERROR "Missing bundle file: ${required_file}")
  endif()
  file(SIZE "${bundle_dir}/${required_file}" file_size)
  if(file_size EQUAL 0)
    message(FATAL_ERROR "Empty bundle file: ${required_file}")
  endif()
endforeach()

foreach(required_directory IN ITEMS
    data/assets data/fonts simulator/fonts)
  file(GLOB_RECURSE runtime_files LIST_DIRECTORIES false
       "${bundle_dir}/${required_directory}/*")
  if(NOT runtime_files)
    message(FATAL_ERROR "Missing or empty bundle directory: ${required_directory}")
  endif()
endforeach()

file(GLOB shaders "${bundle_dir}/data/shaders/bin/*.spv")
if(NOT shaders)
  message(FATAL_ERROR "Bundle has no compiled shaders")
endif()
foreach(required_directory IN ITEMS data/textures simulator/input simulator/output)
  if(NOT IS_DIRECTORY "${bundle_dir}/${required_directory}")
    message(FATAL_ERROR "Missing bundle directory: ${required_directory}")
  endif()
endforeach()
message(STATUS "Verified runtime bundle: ${bundle_dir}")
