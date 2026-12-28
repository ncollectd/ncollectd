set(LIBXSON_SRC buf.h bytestack.h common.h
                      encode.c encode.h
                      json.c
                      lex.c lex.h
                      parser.c parser.h
                      tree.c tree.h
                      value.c value.h
                      struct.c struct.h
                      json_parse.h
                      syaml_scan.c syaml_scan.h
                      syaml_parser.c syaml_parse.h
                      bson.h bson_parser.c bson_parse.h
                      render.c render.h
                      json_render.c json_render.h
                      yaml_render.c yaml_render.h
                      bson_render.c bson_render.h)

add_library(libxson STATIC ${LIBXSON_SRC})
set_target_properties(libxson PROPERTIES PREFIX "")
set_target_properties(libxson PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(test_libxson_syaml EXCLUDE_FROM_ALL syaml_test.c)
target_link_libraries(test_libxson_syaml libxson libutils libtest -lm)
add_dependencies(build_tests test_libxson_syaml)
add_test(NAME test_libxson_syaml COMMAND test_libxson_syaml)

add_executable(test_libxson_bson EXCLUDE_FROM_ALL bson_test.c)
target_link_libraries(test_libxson_bson libxson libutils libtest -lm)
add_dependencies(build_tests test_libxson_bson)
add_test(NAME test_libxson_bson COMMAND test_libxson_bson)

add_executable(test_libxson_struct EXCLUDE_FROM_ALL struct_test.c)
target_link_libraries(test_libxson_struct libxson libutils libtest -lm)
add_dependencies(build_tests test_libxson_struct)
add_test(NAME test_libxson_struct COMMAND test_libxson_struct)

if(HAVE_LINKER_WRAP)
    add_executable(test_libxson_memory EXCLUDE_FROM_ALL memory_test.c)
    # libutils uses the log of libtest, that uses libmetric and libutils: with static
    # libraries it must be before and after it
    target_link_libraries(test_libxson_memory libxson libutils libtest libmetric libutils m
                                              ${TEST_ALLOC_OPTIONS})
    add_dependencies(build_tests test_libxson_memory)
    add_test(NAME test_libxson_memory COMMAND test_libxson_memory)
endif()
