cmake_minimum_required(VERSION 3.16)
project(wsm_dynarmic_bridge LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Provide header-only Boost::headers and Boost::boost IMPORTED targets so no external Boost is required.
add_library(Boost::headers INTERFACE IMPORTED)
set_target_properties(Boost::headers PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/boost_shim"
)
add_library(Boost::boost INTERFACE IMPORTED)
set_target_properties(Boost::boost PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/boost_shim"
)

set(DYNARMIC_FRONTENDS "A64" CACHE STRING "" FORCE)
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_LLVM OFF CACHE BOOL "" FORCE)

set(DYNARMIC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/dynarmic")
add_subdirectory("${DYNARMIC_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/dynarmic_build" EXCLUDE_FROM_ALL)

add_library(wsm_dynarmic_bridge STATIC
    cpp/wsm_dynarmic.cpp
)
target_link_libraries(wsm_dynarmic_bridge PRIVATE dynarmic Boost::headers)
target_include_directories(wsm_dynarmic_bridge PRIVATE
    "${DYNARMIC_ROOT}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/cpp"
)
if (MSVC)
    target_compile_options(wsm_dynarmic_bridge PRIVATE /EHsc /bigobj /DNOMINMAX)
endif()

install(TARGETS wsm_dynarmic_bridge ARCHIVE DESTINATION lib)
# Also install dynarmic and its bundled static libs into lib/
install(TARGETS dynarmic fmt mcl Zydis Zycore ARCHIVE DESTINATION lib)
