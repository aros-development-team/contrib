# Boost package for cmake builds against the AROS SDK.
#
# AROS builds Boost with b2 and installs the headers and the static libraries
# by hand, so the SDK carries none of Boost's own cmake files and
# find_package(Boost CONFIG) finds nothing. This recreates the imported
# targets projects link: Boost::headers / Boost::boost and one Boost::<name>
# per requested component.
#
# Installed as lib/cmake/Boost/BoostConfig.cmake, so the SDK prefix is three
# levels up from this file and nothing needs substituting at build time.

get_filename_component(_boost_prefix "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(Boost_INCLUDE_DIRS "${_boost_prefix}/include")
set(Boost_INCLUDE_DIR "${Boost_INCLUDE_DIRS}")
set(Boost_LIBRARY_DIRS "${_boost_prefix}/lib")
set(Boost_USE_STATIC_LIBS ON)
set(Boost_FOUND TRUE)

if(NOT TARGET Boost::headers)
    add_library(Boost::headers INTERFACE IMPORTED)
    set_target_properties(Boost::headers PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${Boost_INCLUDE_DIRS}")
endif()
if(NOT TARGET Boost::boost)
    add_library(Boost::boost INTERFACE IMPORTED)
    set_target_properties(Boost::boost PROPERTIES
        INTERFACE_LINK_LIBRARIES Boost::headers)
endif()

# What the compression filters of iostreams need at link time.
set(_boost_iostreams_deps
    "${_boost_prefix}/lib/libz.a" "${_boost_prefix}/lib/libbz2.a"
    "${_boost_prefix}/lib/liblzma.a" "${_boost_prefix}/lib/libzstd.a")

set(Boost_LIBRARIES)
foreach(_boost_comp ${Boost_FIND_COMPONENTS})
    set(_boost_lib "${_boost_prefix}/lib/libboost_${_boost_comp}.a")
    if(TARGET Boost::${_boost_comp})
        set(Boost_${_boost_comp}_FOUND TRUE)
    elseif(EXISTS "${_boost_lib}")
        add_library(Boost::${_boost_comp} STATIC IMPORTED)
        set_target_properties(Boost::${_boost_comp} PROPERTIES
            IMPORTED_LOCATION "${_boost_lib}"
            INTERFACE_INCLUDE_DIRECTORIES "${Boost_INCLUDE_DIRS}")
        if(_boost_comp STREQUAL "iostreams")
            set_target_properties(Boost::${_boost_comp} PROPERTIES
                INTERFACE_LINK_LIBRARIES "${_boost_iostreams_deps}")
        endif()
        set(Boost_${_boost_comp}_FOUND TRUE)
    elseif(EXISTS "${Boost_INCLUDE_DIRS}/boost/${_boost_comp}.hpp"
            OR IS_DIRECTORY "${Boost_INCLUDE_DIRS}/boost/${_boost_comp}")
        # A header only library (Boost.System has no library to link any
        # more): the component is just the headers.
        add_library(Boost::${_boost_comp} INTERFACE IMPORTED)
        set_target_properties(Boost::${_boost_comp} PROPERTIES
            INTERFACE_LINK_LIBRARIES Boost::headers)
        set(Boost_${_boost_comp}_FOUND TRUE)
    else()
        set(Boost_${_boost_comp}_FOUND FALSE)
        if(Boost_FIND_REQUIRED_${_boost_comp})
            set(Boost_FOUND FALSE)
            set(Boost_NOT_FOUND_MESSAGE
                "Boost component ${_boost_comp} is not in the AROS SDK (${_boost_lib})")
        endif()
    endif()
    if(Boost_${_boost_comp}_FOUND)
        string(TOUPPER "${_boost_comp}" _boost_comp_uc)
        set(Boost_${_boost_comp_uc}_FOUND TRUE)
        set(Boost_${_boost_comp_uc}_LIBRARY Boost::${_boost_comp})
        list(APPEND Boost_LIBRARIES Boost::${_boost_comp})
    endif()
endforeach()
