add_executable(luna_tests tests.cpp)
target_link_libraries(luna_tests PRIVATE luna::luna)
target_compile_features(luna_tests PRIVATE cxx_std_20)
set_target_properties(luna_tests PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
    # One translation unit holds every template instantiation the cases use.
    target_compile_options(luna_tests PRIVATE /bigobj)
endif()

add_test(NAME luna_tests COMMAND luna_tests)

add_executable(luna_hardening hardening.cpp)
target_link_libraries(luna_hardening PRIVATE luna::luna)
target_compile_features(luna_hardening PRIVATE cxx_std_20)
set_target_properties(luna_hardening PROPERTIES CXX_EXTENSIONS OFF)
add_test(NAME luna_hardening COMMAND luna_hardening)

# Boundary check: every public header must compile on its own, and no public
# header may include a Luau header. This replaces Luna's 55 boundary test files
# with one translation unit and one configure-time check.
add_executable(luna_boundary boundary.cpp)
target_link_libraries(luna_boundary PRIVATE luna::luna)
target_compile_features(luna_boundary PRIVATE cxx_std_20)

add_test(NAME luna_boundary COMMAND luna_boundary)
