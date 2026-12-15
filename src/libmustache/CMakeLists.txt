set(LIBMUSTACHE_SRC mustache.c mustache.h)
add_library(libmustache STATIC ${LIBMUSTACHE_SRC})
set_target_properties(libmustache PROPERTIES PREFIX "")
set_target_properties(libmustache PROPERTIES POSITION_INDEPENDENT_CODE ON)
