# SPDX-FileCopyrightText: 2014 Dan Leinir Turthra Jensen <admin@leinir.dk
#
# Redistribution and use is allowed according to the terms of the BSD license.
# For details see the accompanying COPYING-CMAKE-SCRIPTS file.

# - Try to find the libgit2 library
# Once done this will define
#
#  LIBGIT2_FOUND - System has libgit2
#  LIBGIT2_INCLUDE_DIR - The libgit2 include directory
#  LIBGIT2_INCLUDE_DIRS - The libgit2 include directories
#  LIBGIT2_LIBRARIES - The libraries needed to use libgit2
#  LIBGIT2_DEFINITIONS - Compiler switches required for using libgit2
#  LIBGIT2_VERSION - The libgit2 version


# use pkg-config to get the directories and then use these values
# in the FIND_PATH() and FIND_LIBRARY() calls
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
   pkg_search_module(PC_LIBGIT2 QUIET libgit2)
endif()

set(LIBGIT2_DEFINITIONS ${PC_LIBGIT2_CFLAGS_OTHER})

find_path(LIBGIT2_INCLUDE_DIR NAMES git2.h
   HINTS
   ${PC_LIBGIT2_INCLUDEDIR}
   ${PC_LIBGIT2_INCLUDE_DIRS}
)

find_library(LIBGIT2_LIBRARIES NAMES git2
   HINTS
   ${PC_LIBGIT2_LIBDIR}
   ${PC_LIBGIT2_LIBRARY_DIRS}
)

set(LIBGIT2_INCLUDE_DIRS ${LIBGIT2_INCLUDE_DIR})
set(LIBGIT2_VERSION "")
if(PKG_CONFIG_FOUND AND PC_LIBGIT2_FOUND)
   set(LIBGIT2_VERSION ${PC_LIBGIT2_VERSION})
endif()

if(NOT LIBGIT2_VERSION AND EXISTS "${LIBGIT2_INCLUDE_DIR}/git2/version.h")
   file(STRINGS "${LIBGIT2_INCLUDE_DIR}/git2/version.h" _LIBGIT2_VERSION_LINE
      REGEX "^[ \t]*#[ \t]*define[ \t]+LIBGIT2_VERSION[ \t]+\"[0-9]+\\.[0-9]+\\.[0-9]+")
   if(_LIBGIT2_VERSION_LINE MATCHES "\"([0-9]+\\.[0-9]+\\.[0-9]+)")
      set(LIBGIT2_VERSION "${CMAKE_MATCH_1}")
   endif()
endif()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(libgit2
   REQUIRED_VARS LIBGIT2_LIBRARIES LIBGIT2_INCLUDE_DIR LIBGIT2_VERSION
   VERSION_VAR LIBGIT2_VERSION
   HANDLE_VERSION_RANGE
)

mark_as_advanced(LIBGIT2_INCLUDE_DIR LIBGIT2_LIBRARIES)