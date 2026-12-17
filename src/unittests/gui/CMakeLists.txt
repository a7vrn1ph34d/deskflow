# SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
# SPDX-License-Identifier: MIT

add_subdirectory(config)
add_subdirectory(core)

create_test(
  NAME LoggerTests
  DEPENDS gui
  SOURCE LoggerTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)

create_test(
  NAME HistorySearchTests
  DEPENDS gui
  SOURCE HistorySearchTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)

# fork: the settings are sections of the main window (off screen, in a temporary home)
create_test(
  NAME MainWindowSectionsTests
  DEPENDS gui
  SOURCE MainWindowSectionsTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
)

if(UNIX AND NOT APPLE)
  create_test(
    NAME DBusMenuExporterTests
    DEPENDS gui
    SOURCE DBusMenuExporterTests.cpp
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/gui"
    LIBS Qt6::DBus
  )
endif()
