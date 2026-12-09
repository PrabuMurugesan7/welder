# Copy the SDK's runtime dependency closure beside the Windows executables.
if(POLICY CMP0207)
  cmake_policy(SET CMP0207 NEW)
endif()
if(DEFINED PROGRAM)
  set(binary "${PROGRAM}")
  set(kind EXECUTABLES)
else()
  set(binary "${OCIO_DLL}")
  set(kind LIBRARIES)
endif()
get_filename_component(sdk_bin "${binary}" DIRECTORY)
set(CMAKE_GET_RUNTIME_DEPENDENCIES_TOOL dumpbin)
set(CMAKE_GET_RUNTIME_DEPENDENCIES_COMMAND "${DUMPBIN}")
file(GLOB crt_dirs "$ENV{VCToolsRedistDir}/x64/Microsoft.VC*.CRT")
file(GET_RUNTIME_DEPENDENCIES ${kind} "${binary}" DIRECTORIES "${sdk_bin}" ${crt_dirs}
     PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-"
     POST_EXCLUDE_REGEXES "[/\\\\][Ss]ystem32[/\\\\]"
     RESOLVED_DEPENDENCIES_VAR dependencies)
foreach(dll IN ITEMS "${binary}" ${dependencies})
  file(COPY "${dll}" DESTINATION "${DEST}")
endforeach()

# vcpkg stages redistributable tools under tools/<port>, with notices in share/<port>.
if(DEFINED PROGRAM AND EXISTS "${sdk_bin}/../../share/alembic/copyright")
  foreach(port IN ITEMS alembic hdf5 imath libaec zlib)
    if(EXISTS "${sdk_bin}/../../share/${port}/copyright")
      file(MAKE_DIRECTORY "${DEST}/licenses")
      configure_file("${sdk_bin}/../../share/${port}/copyright" "${DEST}/licenses/${port}.txt" COPYONLY)
    endif()
  endforeach()
endif()
