set(NCOLLECTD_SRC ../plugin.h
                  ../ncollectd.h
                  ../log.h
                  cmd.c cmd.h
                  ncollectd.c
                  configfile.c configfile.h
                  filter.c filter.h
                  globals.c globals.h
                  queue.c queue.h
                  journal.c journal.h
                  plugin.c plugin_internal.h
                  plugin_match.c plugin_match.h
                  plugin_stats.c plugin_stats.h
                  plugin_read.c
                  plugin_write.c
                  plugin_notify.c
                  notify_rules.c notify_rules.h
                  httpd.c httpd.h)

add_executable(ncollectd ${NCOLLECTD_SRC})

set(NCOLLECTD_LIBS libhttp libmetric libutils libmdb libmql libmustache libformat libxson libutils libconfig libcompress)
if(BUILD_LINUX)
    find_package(LibCap)
    if(LIBCAP_FOUND)
        list(APPEND NCOLLECTD_LIBS LibCap::LibCap)
    endif()
endif()

find_package(LibAtomic)
if(LIBATOMIC_FOUND)
    list(APPEND NCOLLECTD_LIBS LibAtomic::LibAtomic)
endif()

list(APPEND NCOLLECTD_LIBS Math::Math Threads::Threads ${CMAKE_DL_LIBS})

target_link_libraries(ncollectd ${NCOLLECTD_LIBS})
set_target_properties(ncollectd PROPERTIES ENABLE_EXPORTS ON)

install(TARGETS ncollectd DESTINATION ${CMAKE_INSTALL_SBINDIR})
configure_file(ncollectd.1 ncollectd.1 @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/ncollectd.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
configure_file(ncollectd.conf.5 ncollectd.conf.5 @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/ncollectd.conf.5 DESTINATION ${CMAKE_INSTALL_MANDIR}/man5)

configure_file(ncollectd.conf.in ncollectd.conf @ONLY)
install(CODE "
    if(NOT EXISTS \"\$ENV{DESTDIR}${NCOLLECTD_CONFIG_INSTALL_DIR}/ncollectd.conf\")
        file(INSTALL \"${CMAKE_BINARY_DIR}/src/ncollectd/ncollectd.conf\"
             DESTINATION \"${NCOLLECTD_CONFIG_INSTALL_DIR}\")
    endif()
")

add_executable(test_notify_rules EXCLUDE_FROM_ALL notify_rules_test.c notify_rules.c)
target_link_libraries(test_notify_rules libmdb libmql libmustache libtest libconfig libmetric
                                        libxson libutils m Threads::Threads)
add_dependencies(build_tests test_notify_rules)
add_test(NAME test_notify_rules COMMAND test_notify_rules)

add_executable(test_plugin_read EXCLUDE_FROM_ALL plugin_read_test.c plugin_stats.c)
target_link_libraries(test_plugin_read libtest libmetric libutils m Threads::Threads)
add_dependencies(build_tests test_plugin_read)
add_test(NAME test_plugin_read COMMAND test_plugin_read)

add_executable(test_journal EXCLUDE_FROM_ALL journal_test.c)
target_link_libraries(test_journal libtest libmetric libutils libcompress m Threads::Threads)
add_dependencies(build_tests test_journal)
add_test(NAME test_journal COMMAND test_journal)

# if BUILD_FEATURE_DAEMON
# ncollectd_CPPFLAGS += -DPIDFILE='"${localstatedir}/run/${PACKAGE_NAME}.pid"'
# endif
