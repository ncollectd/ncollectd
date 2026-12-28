include(CheckCSourceCompiles)

function(check_linker_wrap)
# whether the linker can replace the functions of the C library: the tests that use
# libtest/alloc.h need it to make the allocations fail
    set(CMAKE_REQUIRED_LIBRARIES "-Wl,--wrap=malloc")
    check_c_source_compiles( "
#include <stdlib.h>
void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    return __real_malloc(size);
}
int main(void)
{
    free(malloc(1));
    return 0;
}
" HAVE_LINKER_WRAP)

    if(HAVE_LINKER_WRAP)
        set(TEST_ALLOC_OPTIONS
            "-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=strdup,--wrap=strndup"
            PARENT_SCOPE)
    endif()
endfunction()
