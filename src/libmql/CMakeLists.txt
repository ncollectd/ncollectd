set(LIBMQL_SCANNER_H "${CMAKE_CURRENT_BINARY_DIR}/scanner.h")
set(LIBMQL_SCANNER_C "${CMAKE_CURRENT_BINARY_DIR}/scanner.c")
set(LIBMQL_PARSER_H "${CMAKE_CURRENT_BINARY_DIR}/parser.h")
set(LIBMQL_PARSER_C "${CMAKE_CURRENT_BINARY_DIR}/parser.c")

gperf_generate(functions.gperf "${CMAKE_CURRENT_BINARY_DIR}/functions.h" LIBMQL_FUNCTIONS_H)

# The query language: it does not use libmdb, the series of a query are read
# from a source (see source.h), that the database implements.
set(LIBMQL_SRC mql.c mql.h
               source.h
               cfunction.h
               functions.c
               cfunctions.c
               aggregate.c
               eval.c
               node.c node.h
               util.c util.h
               value.c value.h
               "${LIBMQL_FUNCTIONS_H}"
               "${LIBMQL_SCANNER_C}" "${LIBMQL_SCANNER_H}"
               "${LIBMQL_PARSER_C}" "${LIBMQL_PARSER_H}")

flex_target(LIBMQL_SCANNER "${CMAKE_CURRENT_SOURCE_DIR}/scanner.l"
            "${LIBMQL_SCANNER_C}" DEFINES_FILE "${LIBMQL_SCANNER_H}")
bison_target(LIBMQL_PARSER "${CMAKE_CURRENT_SOURCE_DIR}/parser.y"
             "${LIBMQL_PARSER_C}" DEFINES_FILE "${LIBMQL_PARSER_H}")
add_flex_bison_dependency(LIBMQL_SCANNER LIBMQL_PARSER)

add_library(libmql STATIC ${LIBMQL_SCANNER_C} "${LIBMQL_PARSER_C}" ${LIBMQL_SRC})
set_target_properties(libmql PROPERTIES PREFIX "")
set_target_properties(libmql PROPERTIES POSITION_INDEPENDENT_CODE ON)

configure_file(ncollectd-mql.5 ncollectd-mql.5 @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/ncollectd-mql.5 DESTINATION ${CMAKE_INSTALL_MANDIR}/man5)

add_executable(test_libmql_value EXCLUDE_FROM_ALL value_test.c)
target_link_libraries(test_libmql_value libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmql_value)
add_test(NAME test_libmql_value COMMAND test_libmql_value)

# The queries of these tests read the series of a database: only the tests
# use libmdb.
add_executable(test_libmql_budget EXCLUDE_FROM_ALL budget_test.c)
target_link_libraries(test_libmql_budget libmdb libmql libtest libmetric libxson libutils m
                                         Threads::Threads)
add_dependencies(build_tests test_libmql_budget)
add_test(NAME test_libmql_budget COMMAND test_libmql_budget)

file(GLOB LIBMQL_MQL_TESTS "${CMAKE_CURRENT_SOURCE_DIR}/testdata/*.test")
add_executable(test_libmql_mql EXCLUDE_FROM_ALL mql_test.c)
target_link_libraries(test_libmql_mql libmdb libmql libtest libmetric libxson libutils m)
add_dependencies(build_tests test_libmql_mql)
add_test(NAME test_libmql_mql COMMAND test_libmql_mql ${LIBMQL_MQL_TESTS})
# the same queries with the other reverse index of the database
add_test(NAME test_libmql_mql_index_global
         COMMAND test_libmql_mql -i global ${LIBMQL_MQL_TESTS})
