set(LIBMUSTACHE_SRC mustache.c mustache.h)
add_library(libmustache STATIC ${LIBMUSTACHE_SRC})
set_target_properties(libmustache PROPERTIES PREFIX "")
set_target_properties(libmustache PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(test_libmustache EXCLUDE_FROM_ALL mustache_test.c)
target_link_libraries(test_libmustache libmustache libxson libutils libtest libmetric libutils -lm)
add_dependencies(build_tests test_libmustache)
add_test(NAME test_libmustache COMMAND test_libmustache)

add_executable(test_libmustache_spec EXCLUDE_FROM_ALL mustache_spec_test.c)
target_link_libraries(test_libmustache_spec libmustache)
add_dependencies(build_tests test_libmustache_spec)
add_test(NAME test_libmustache_spec COMMAND test_libmustache_spec)
