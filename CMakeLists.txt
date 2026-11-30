# The Polygon STEP reader library: one shared library holding the wrapper and a static OCCT.
#
# Configured by scripts/build, which first fetches OCCT at its pinned tag, checks its SHA-256, and builds and
# installs it static into build/occt-install. Pass that folder as OCCT_INSTALL_DIR.

cmake_minimum_required(VERSION 3.21)
project(polygon_step_reader VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# Nothing is exported unless the header marks it.
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

if(NOT OCCT_INSTALL_DIR)
  message(FATAL_ERROR "OCCT_INSTALL_DIR is not set: run scripts/build, which builds OCCT first")
endif()
find_package(OpenCASCADE CONFIG REQUIRED PATHS "${OCCT_INSTALL_DIR}" NO_DEFAULT_PATH)
# OCCT's config leaves this empty for a static build.
if(OpenCASCADE_BUILD_SHARED_LIBS)
  message(FATAL_ERROR "OCCT at ${OCCT_INSTALL_DIR} is shared: the library links a static OCCT")
endif()

add_library(polygon_step_reader SHARED src/polygon_step_reader.cpp)
target_include_directories(polygon_step_reader PRIVATE include ${OpenCASCADE_INCLUDE_DIR})
target_compile_definitions(polygon_step_reader PRIVATE POLYGON_STEP_READER_BUILDING)
# OCCT compiles its static toolkits with OCCT_STATIC_BUILD, which empties its Standard_EXPORT macro. Its installed
# config does not pass that on, and without it Standard_EXPORT is __declspec(dllexport) on Windows: every inline OCCT
# function this file instantiates would then be exported from our DLL (measured on the first Windows CI build:
# ??_FOSD_MemInfo, ??_FStandard_OutOfMemory, DESTEP_Parameters::GetString). Elsewhere the macro is empty either way.
target_compile_definitions(polygon_step_reader PRIVATE OCCT_STATIC_BUILD)
# OCC_CONVERT_SIGNALS makes OCC_CATCH_SIGNALS arm a handler on Linux and macOS, as OCCT's own build defines it.
if(NOT MSVC)
  target_compile_definitions(polygon_step_reader PRIVATE OCC_CONVERT_SIGNALS)
endif()

# The toolkits the reader needs: OCCT's config resolves the rest from each one's own dependencies. The linker keeps
# only the objects these calls reach, so the visualisation toolkits OCCT's dependency list names stay out of the file.
set(POLYGON_STEP_READER_OCCT_TOOLKITS TKDESTEP TKXSBase TKShHealing TKTopAlgo TKGeomAlgo TKBRep TKGeomBase TKG3d TKG2d TKMath TKernel)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # The version script exports the header's five calls and nothing else; --exclude-libs keeps every static archive's
  # symbols local even where OCCT marks them default.
  target_link_libraries(polygon_step_reader PRIVATE -Wl,--start-group ${POLYGON_STEP_READER_OCCT_TOOLKITS} -Wl,--end-group)
  target_link_options(polygon_step_reader PRIVATE
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/exports.map"
    "-Wl,--exclude-libs,ALL"
    "-Wl,--no-undefined"
    "-Wl,--gc-sections"
    "-static-libstdc++"
    "-static-libgcc")
  set_target_properties(polygon_step_reader PROPERTIES OUTPUT_NAME polygon_step_reader)
elseif(APPLE)
  target_link_libraries(polygon_step_reader PRIVATE ${POLYGON_STEP_READER_OCCT_TOOLKITS})
  target_link_options(polygon_step_reader PRIVATE
    "-Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/src/exports.txt"
    "-Wl,-dead_strip")
  set_target_properties(polygon_step_reader PROPERTIES OUTPUT_NAME polygon_step_reader)
elseif(WIN32)
  # A DLL exports only what __declspec(dllexport) marks, which is the header's five calls.
  target_link_libraries(polygon_step_reader PRIVATE ${POLYGON_STEP_READER_OCCT_TOOLKITS})
  set_target_properties(polygon_step_reader PROPERTIES OUTPUT_NAME polygon_step_reader PREFIX "")
  # The static C runtime, so the DLL needs no Visual C++ redistributable beside it.
  set_property(TARGET polygon_step_reader PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

install(TARGETS polygon_step_reader LIBRARY DESTINATION . RUNTIME DESTINATION . ARCHIVE DESTINATION lib)
