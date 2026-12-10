################################################################################
# Tests/CMakeLists.txt — the rule corpus
#
# Each corpus file declares the violations it expects with '//@ R###' markers on
# the lines they belong to, and is one CTest case. The extension picks the
# language and therefore the rule set: .c is MISRA C, .cpp is MISRA C++.
# Whole-program groups (corpus/system/) and compilation-database cases
# (corpus/database/) are one case per directory.
################################################################################

add_executable(envy_ast_tests
    runner/test_runner.cpp)

target_link_libraries(envy_ast_tests PRIVATE envy_ast_core)

# The runner asks LLVM for its default target -- the system the corpus is parsed for
# -- so it includes LLVM's headers itself; the core keeps them private.
target_include_directories(envy_ast_tests SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})

file(GLOB_RECURSE ENVY_AST_CORPUS CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/corpus/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/corpus/*.cpp")

foreach(case_file ${ENVY_AST_CORPUS})
    # Whole-program cases live under corpus/system/<case>/ and are registered per
    # directory below: analysed one translation unit at a time they could never
    # produce the cross-file violation they exist to check.
    if(case_file MATCHES "/corpus/system/")
        continue()
    endif()
    # So are compilation-database cases, under corpus/database/<case>/: a source there
    # is read with the command its case's database states, never with '-std=' alone.
    if(case_file MATCHES "/corpus/database/")
        continue()
    endif()
    file(RELATIVE_PATH case_name "${CMAKE_CURRENT_SOURCE_DIR}/corpus" "${case_file}")
    add_test(NAME "corpus/${case_name}"
             COMMAND envy_ast_tests "${case_file}")
    # A fixture marked '//@only-on <system>' is skipped on every other system, and the
    # runner says so with 77.
    set_tests_properties("corpus/${case_name}" PROPERTIES SKIP_RETURN_CODE 77)
endforeach()

# One CTest case per whole-program group: the directory is the unit, so all its
# translation units are analysed together and the whole-program rules can fire.
file(GLOB ENVY_AST_SYSTEM_CASES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/corpus/system/*")

foreach(case_dir ${ENVY_AST_SYSTEM_CASES})
    if(NOT IS_DIRECTORY "${case_dir}")
        continue()
    endif()
    get_filename_component(case_name "${case_dir}" NAME)
    add_test(NAME "corpus/system/${case_name}"
             COMMAND envy_ast_tests "${case_dir}")
endforeach()

# One CTest case per compilation-database case: the directory's compile_commands.json,
# its directory written '@CASE_DIR@', is analysed as 'analyse --compile-db' analyses
# one, so the compiler each command names, and what the driver says of the command,
# reach the parser as they do for a user. A source the run must refuse is marked
# '//@refused <what the driver says>'.
file(GLOB ENVY_AST_DATABASE_CASES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/corpus/database/*")

foreach(case_dir ${ENVY_AST_DATABASE_CASES})
    if(NOT IS_DIRECTORY "${case_dir}")
        continue()
    endif()
    get_filename_component(case_name "${case_dir}" NAME)
    add_test(NAME "corpus/database/${case_name}"
             COMMAND envy_ast_tests "${case_dir}")
endforeach()
