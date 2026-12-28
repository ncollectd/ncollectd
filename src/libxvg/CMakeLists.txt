set(LIBXVG_SRC xvg.h
               blend.c
               canvas.c
               font.c
               matrix.c
               paint.c
               path.c
               surface.c
               rasterize.c
               utils.h
               private.h
               stb-truetype.h
               png.c png.h
               sixel.c sixel.h
               svg.c svg.h
               ft-math.c ft-math.h
               ft-raster.c ft-raster.h
               ft-stroker.c ft-stroker.h
               ft-types.h)

add_library(libxvg STATIC ${LIBXVG_SRC})
target_link_libraries(libxvg libcompress)
set_target_properties(libxvg PROPERTIES PREFIX "")
set_target_properties(libxvg PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(HAVE_LINKER_WRAP)
    add_executable(test_libxvg_memory EXCLUDE_FROM_ALL memory_test.c)
    # libutils uses the log of libtest, that uses libmetric and libutils: with static
    # libraries it must be before and after it
    target_link_libraries(test_libxvg_memory libxvg libutils libtest libmetric libutils m
                                             ${TEST_ALLOC_OPTIONS})
    add_dependencies(build_tests test_libxvg_memory)
    add_test(NAME test_libxvg_memory COMMAND test_libxvg_memory)
endif()
