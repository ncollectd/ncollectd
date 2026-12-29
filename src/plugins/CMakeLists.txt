set(ENABLE_ALL_PLUGINS AUTO CACHE STRING "Default for the plugins not set explicitly: AUTO (plugin default), ON (all required) or OFF (all disabled)")
set_property(CACHE ENABLE_ALL_PLUGINS PROPERTY STRINGS AUTO ON OFF)

# Every plugin has a tri-state option PLUGIN_<NAME>:
#   AUTO  build the plugin if its requirements are met, skip it otherwise.
#   ON    the plugin is required: the configuration fails if it cannot be built.
#   OFF   do not build the plugin.
# ENABLE_ALL_PLUGINS sets the value of the plugins that are not set
# explicitly: AUTO keeps the default of each plugin, ON makes all of them
# required and OFF disables all of them.
function(plugin_option _PLUGIN_VAR _PLUGIN_HELP _PLUGIN_ENABLED)
    if(ENABLE_ALL_PLUGINS STREQUAL "AUTO")
        if(_PLUGIN_ENABLED)
            set(_ENABLE_PLUGIN AUTO)
        else()
            set(_ENABLE_PLUGIN OFF)
        endif()
    elseif(ENABLE_ALL_PLUGINS)
        set(_ENABLE_PLUGIN ON)
    else()
        set(_ENABLE_PLUGIN OFF)
    endif()

    # ${_PLUGIN_VAR}_DEFAULT records the default applied to a plugin that was
    # not set explicitly, so the default can follow ENABLE_ALL_PLUGINS when it
    # changes in an existing build directory. A value given with -D (detected
    # by the help string that cmake sets for it) or edited in the cache is
    # explicit and never overwritten; "cmake -U${_PLUGIN_VAR}" returns the
    # plugin to its default.
    set(_PLUGIN_EXPLICIT OFF)
    if(DEFINED CACHE{${_PLUGIN_VAR}})
        get_property(_PLUGIN_CACHE_HELP CACHE ${_PLUGIN_VAR} PROPERTY HELPSTRING)
        if(_PLUGIN_CACHE_HELP STREQUAL "No help, variable specified on the command line.")
            set(_PLUGIN_EXPLICIT ON)
        elseif(NOT DEFINED CACHE{${_PLUGIN_VAR}_DEFAULT})
            set(_PLUGIN_EXPLICIT ON)
        elseif(NOT "$CACHE{${_PLUGIN_VAR}}" STREQUAL "$CACHE{${_PLUGIN_VAR}_DEFAULT}")
            set(_PLUGIN_EXPLICIT ON)
        endif()
    endif()

    if(_PLUGIN_EXPLICIT)
        unset(${_PLUGIN_VAR}_DEFAULT CACHE)
    else()
        set(${_PLUGIN_VAR} ${_ENABLE_PLUGIN} CACHE STRING "" FORCE)
        set(${_PLUGIN_VAR}_DEFAULT ${_ENABLE_PLUGIN} CACHE INTERNAL "Default applied to ${_PLUGIN_VAR}")
    endif()
    # The entry may exist as BOOL (-DPLUGIN_X:BOOL=ON or an old cache).
    set_property(CACHE ${_PLUGIN_VAR} PROPERTY TYPE STRING)
    set_property(CACHE ${_PLUGIN_VAR} PROPERTY HELPSTRING "${_PLUGIN_HELP}: AUTO|ON|OFF")
    set_property(CACHE ${_PLUGIN_VAR} PROPERTY STRINGS AUTO ON OFF)

    string(TOUPPER "$CACHE{${_PLUGIN_VAR}}" _PLUGIN_VALUE)
    if(NOT _PLUGIN_VALUE MATCHES "^(AUTO|ON|OFF|YES|NO|TRUE|FALSE|Y|N|1|0)$")
        message(FATAL_ERROR "Invalid value '$CACHE{${_PLUGIN_VAR}}' for ${_PLUGIN_VAR}, "
                            "must be one of: AUTO, ON or OFF")
    endif()
endfunction()

file(GLOB plugin_list LIST_DIRECTORIES true ${CMAKE_CURRENT_SOURCE_DIR}/*)
foreach(dir ${plugin_list})
    if(IS_DIRECTORY ${dir})
        if(EXISTS "${dir}/CMakeLists.txt")
            add_subdirectory(${dir})
            get_filename_component(PLUGIN_NAME ${dir} NAME)
            list(APPEND PLUGINS ${PLUGIN_NAME})
        endif()
    endif()
endforeach()

configure_file(ncollectd-plugins.5 ncollectd-plugins.5 @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/ncollectd-plugins.5 DESTINATION ${CMAKE_INSTALL_MANDIR}/man5)

# Every plugin sets BUILD_PLUGIN_<NAME> and BUILD_PLUGIN_<NAME>_REASON in this
# directory with PARENT_SCOPE, so the summary is made here. The root prints
# PLUGINS_SUMMARY after its own summary, and fails with PLUGINS_REQUIRED_FAILED
# if a required plugin cannot be built.
set(PLUGINS_SUMMARY "")
set(PLUGINS_REQUIRED_FAILED "")
foreach(PLUGIN IN LISTS PLUGINS)
    string(TOUPPER "PLUGIN_${PLUGIN}" PLUGIN_VAR)
    string(TOUPPER "BUILD_PLUGIN_${PLUGIN}" BUILD_PLUGIN)
    string(LENGTH "${PLUGIN}" PLUGIN_LENGTH)
    math(EXPR PLUGIN_SPACES_LENGTH "(20-${PLUGIN_LENGTH})/2")
    set(PLUGIN_SPACES "")
    foreach(_ID RANGE ${PLUGIN_SPACES_LENGTH})
        set(PLUGIN_SPACES " .${PLUGIN_SPACES}")
    endforeach()
    math(EXPR PLUGIN_SPACES_ODD "${PLUGIN_LENGTH}%2")
    if(PLUGIN_SPACES_ODD EQUAL "1")
        string(PREPEND PLUGIN_SPACES " ")
    endif()
    if(${${BUILD_PLUGIN}})
        list(APPEND PLUGINS_SUMMARY "${PLUGIN} ${PLUGIN_SPACES} yes")
    else()
        if(${BUILD_PLUGIN}_REASON)
            set(PLUGIN_REASON "${${BUILD_PLUGIN}_REASON}")
            list(APPEND PLUGINS_SUMMARY "${PLUGIN} ${PLUGIN_SPACES} no (${PLUGIN_REASON})")
        else()
            set(PLUGIN_REASON "requirements not met")
            list(APPEND PLUGINS_SUMMARY "${PLUGIN} ${PLUGIN_SPACES} no")
        endif()
        # A plugin set to ON (not AUTO) is required.
        string(TOUPPER "${${PLUGIN_VAR}}" PLUGIN_VALUE)
        if(${PLUGIN_VAR} AND NOT PLUGIN_VALUE STREQUAL "AUTO")
            string(APPEND PLUGINS_REQUIRED_FAILED "\n  ${PLUGIN}: ${PLUGIN_REASON}")
        endif()
    endif()
endforeach()

set(PLUGINS_SUMMARY "${PLUGINS_SUMMARY}" PARENT_SCOPE)
set(PLUGINS_REQUIRED_FAILED "${PLUGINS_REQUIRED_FAILED}" PARENT_SCOPE)
