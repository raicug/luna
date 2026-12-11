include(FetchContent)

# Luau's older minimum CMake version must not discard local option values.
if(NOT DEFINED CMAKE_POLICY_DEFAULT_CMP0077)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
endif()

set(LUNA_LUAU_VERSION "0.730" CACHE STRING "Pinned Luau revision")

# Allow an already-populated Luau checkout to be used instead of a network
# fetch. This keeps offline builds working and lets a consumer share one copy.
set(LUNA_LUAU_SOURCE "" CACHE PATH "Existing Luau source tree to build against")

# Luau builds a CLI and a test harness by default; luna wants neither.
if(NOT DEFINED LUAU_BUILD_CLI)
    set(LUAU_BUILD_CLI OFF)
endif()
if(NOT DEFINED LUAU_BUILD_TESTS)
    set(LUAU_BUILD_TESTS OFF)
endif()
if(NOT DEFINED LUAU_BUILD_WEB)
    set(LUAU_BUILD_WEB OFF)
endif()
if(NOT DEFINED LUAU_BUILD_SHARED)
    set(LUAU_BUILD_SHARED OFF)
endif()

if(TARGET Luau.VM AND TARGET Luau.Compiler)
    # Reuse a Luau dependency supplied by the parent build.
elseif(LUNA_LUAU_SOURCE)
    if(NOT EXISTS "${LUNA_LUAU_SOURCE}/CMakeLists.txt")
        # The path lives in CMakeCache.txt, so it outlives the checkout it named;
        # say how to get out of that rather than only that it is wrong.
        if(EXISTS "${LUNA_LUAU_SOURCE}")
            set(_luna_luau_problem "exists but has no Luau CMakeLists.txt")
        else()
            set(_luna_luau_problem "does not exist")
        endif()
        message(FATAL_ERROR
            "LUNA_LUAU_SOURCE is '${LUNA_LUAU_SOURCE}', which "
            "${_luna_luau_problem}. The value is remembered in this build "
            "directory's CMakeCache.txt from an earlier configure, so it may "
            "point at a checkout that has since moved or been deleted.\n"
            "To fetch Luau instead, configure again with -DLUNA_LUAU_SOURCE=\n"
            "To use another checkout, pass -DLUNA_LUAU_SOURCE=<path to luau>")
    endif()
    add_subdirectory("${LUNA_LUAU_SOURCE}" "${CMAKE_BINARY_DIR}/_luau"
                     EXCLUDE_FROM_ALL)
else()
    # luna needs only Luau.VM, Luau.Compiler and what they pull in. Excluding
    # Luau from "all" skips Analysis, CodeGen and the rest; the targets luna
    # links are still built because they are dependencies.
    set(_luna_luau_exclude "")
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.28)
        set(_luna_luau_exclude EXCLUDE_FROM_ALL)
    endif()
    FetchContent_Declare(
        Luau
        GIT_REPOSITORY https://github.com/luau-lang/luau.git
        GIT_TAG ${LUNA_LUAU_VERSION}
        GIT_SHALLOW TRUE
        ${_luna_luau_exclude}
    )
    FetchContent_MakeAvailable(Luau)
endif()

foreach(_luna_luau_target Luau.VM Luau.Compiler)
    if(NOT TARGET ${_luna_luau_target})
        message(FATAL_ERROR
            "${_luna_luau_target} was not created by the Luau build")
    endif()
    get_target_property(_luna_luau_type ${_luna_luau_target} TYPE)
    if(NOT _luna_luau_type STREQUAL "STATIC_LIBRARY")
        message(FATAL_ERROR
            "${_luna_luau_target} is ${_luna_luau_type}; luna links Luau "
            "statically")
    endif()
endforeach()

# luna's public headers name lua_State, so every consumer needs Luau's include
# directories. They are exported as SYSTEM so /W4 and -Wall stay pointed at
# luna's own code.
get_target_property(_luna_luau_vm_include Luau.VM INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(_luna_luau_cc_include Luau.Compiler INTERFACE_INCLUDE_DIRECTORIES)

set(LUNA_LUAU_INCLUDE_DIRS "")
if(_luna_luau_vm_include)
    list(APPEND LUNA_LUAU_INCLUDE_DIRS ${_luna_luau_vm_include})
endif()
if(_luna_luau_cc_include)
    list(APPEND LUNA_LUAU_INCLUDE_DIRS ${_luna_luau_cc_include})
endif()
list(REMOVE_DUPLICATES LUNA_LUAU_INCLUDE_DIRS)
