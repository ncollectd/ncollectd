set(LIBGRAPH_SRC graph.c graph.h internal.h
                 draw.c scale.c data.c timeaxis.c legend.c grid.c layout.c timeseries.c
                 heatmap.c build_heatmap.c state.c build_state.c
                 parsetime.c parsetime.h
                 palette.c palette.h
                 template.c template.h
                 build.c build.h
                 error.h
                 locale.c
                 )

add_library(libgraph STATIC ${LIBGRAPH_SRC})
set_target_properties(libgraph PROPERTIES PREFIX "")
set_target_properties(libgraph PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(libgraph libmql libxvg libxson libmetric libutils m)

add_executable(test_libgraph_template EXCLUDE_FROM_ALL template_test.c)
target_link_libraries(test_libgraph_template libgraph libmql libxson libtest libmetric libutils
                      libtest libmetric libutils m)
add_dependencies(build_tests test_libgraph_template)
add_test(NAME test_libgraph_template COMMAND test_libgraph_template)

add_executable(test_libgraph_build EXCLUDE_FROM_ALL build_test.c)
target_link_libraries(test_libgraph_build libgraph libmql libxson libtest libmetric libutils
                      libtest libmetric libutils m)
add_dependencies(build_tests test_libgraph_build)
add_test(NAME test_libgraph_build COMMAND test_libgraph_build)

if(HAVE_LINKER_WRAP)
    add_executable(test_libgraph_memory EXCLUDE_FROM_ALL memory_test.c)
    target_link_libraries(test_libgraph_memory libgraph libmql libxson libtest libmetric libutils
                          libtest libmetric libutils m ${TEST_ALLOC_OPTIONS})
    add_dependencies(build_tests test_libgraph_memory)
    add_test(NAME test_libgraph_memory COMMAND test_libgraph_memory)
endif()

configure_file(ncollectd-graph.5 ncollectd-graph.5 @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/ncollectd-graph.5 DESTINATION ${CMAKE_INSTALL_MANDIR}/man5)
