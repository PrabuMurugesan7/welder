# Copy the SDK's runtime dependency closure beside the Windows executables.
if(POLICY CMP0207)
  cmake_policy(SET CMP0207 NEW)
endif()
get_filename_component(sdk_bin "${OCIO_DLL}" DIRECTORY)
set(CMAKE_GET_RUNTIME_DEPENDENCIES_TOOL dumpbin)
set(CMAKE_GET_RUNTIME_DEPENDENCIES_COMMAND "${DUMPBIN}")
file(GET_RUNTIME_DEPENDENCIES LIBRARIES "${OCIO_DLL}" DIRECTORIES "${sdk_bin}"
     PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
     POST_EXCLUDE_REGEXES "[/\\\\][Ss]ystem32[/\\\\]"
     RESOLVED_DEPENDENCIES_VAR dependencies)
foreach(dll IN ITEMS "${OCIO_DLL}" ${dependencies})
  file(COPY "${dll}" DESTINATION "${DEST}")
endforeach()
