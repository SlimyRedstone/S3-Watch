# Run update_eez.py at configure time so EEZ-Studio source files in ui/
# are renamed with this app's prefix before they are compiled. The script
# is idempotent, so re-running on every configure is safe.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
    execute_process(
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/update_eez.py
        WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
        RESULT_VARIABLE _eez_rc
        OUTPUT_QUIET
    )
    if(NOT _eez_rc EQUAL 0)
        message(WARNING "update_eez.py failed (rc=${_eez_rc}) at ${CMAKE_CURRENT_LIST_DIR}")
    endif()
else()
    message(WARNING "Python3 not found; skipping update_eez.py")
endif()

# ESP-IDF parses each component's CMakeLists.txt in CMake script mode for
# metadata extraction BEFORE the real configure step. CONFIGURE_DEPENDS is
# not allowed in script mode, so guard it with a check on CMAKE_PROJECT_NAME
# (only set during the real configure). New .c/.cpp files are picked up
# automatically during real builds; in script mode we still glob normally.
if(DEFINED CMAKE_PROJECT_NAME)
    file(GLOB_RECURSE PROJ_SRCS_C   CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/*.c)
    file(GLOB_RECURSE PROJ_SRCS_CPP CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/*.cpp)
else()
    file(GLOB_RECURSE PROJ_SRCS_C   ${CMAKE_CURRENT_LIST_DIR}/*.c)
    file(GLOB_RECURSE PROJ_SRCS_CPP ${CMAKE_CURRENT_LIST_DIR}/*.cpp)
endif()
# fonts/: source TTF files (two are named .c), not code. The EEZ fonts are in ui/fonts/.
list(FILTER PROJ_SRCS_C EXCLUDE REGEX "/ClockApp/fonts/")

idf_component_register(
    SRCS ${PROJ_SRCS_C} ${PROJ_SRCS_CPP}
    INCLUDE_DIRS
        ${CMAKE_CURRENT_LIST_DIR}
    PRIV_INCLUDE_DIRS
        ${CMAKE_CURRENT_LIST_DIR}/ui    # private: other apps have their own screens.h / vars.h
    REQUIRES UserButton
    PRIV_REQUIRES Settings Recorder
    WHOLE_ARCHIVE   # Keep static plugin registrar linked.
)

set_source_files_properties(
    ${PROJ_SRCS_CPP}
    PROPERTIES
        COMPILE_FLAGS "-Wno-missing-field-initializers"
)
