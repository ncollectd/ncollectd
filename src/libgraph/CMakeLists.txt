set(LIBGRAPH_SRC graph.c graph.h
                 parsetime.c
                 )

add_library(libgraph STATIC ${LIBGRAPH_SRC})
set_target_properties(libgraph PROPERTIES PREFIX "")
set_target_properties(libgraph PROPERTIES POSITION_INDEPENDENT_CODE ON)
