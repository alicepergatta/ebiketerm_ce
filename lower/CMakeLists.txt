cmake_minimum_required(VERSION 3.16)
find_program(PYTHON_CMD NAMES python3 python REQUIRED)
execute_process(
    COMMAND "${PYTHON_CMD}" "${CMAKE_CURRENT_LIST_DIR}/../scripts/version_bump.py" "lower"
)
# Спільний компонент протоколу (../proto) та редакції (../edition або приватний EBT_OVERLAY_DIR)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../proto")
if(DEFINED ENV{EBT_OVERLAY_DIR} AND EXISTS "$ENV{EBT_OVERLAY_DIR}")
    list(APPEND EXTRA_COMPONENT_DIRS "$ENV{EBT_OVERLAY_DIR}")
else()
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../edition")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ebiketerm_lower)

add_custom_target(copy_named_bin ALL
    COMMAND "${PYTHON_CMD}" "${CMAKE_CURRENT_LIST_DIR}/../scripts/copy_named_bin.py" "lower" "${CMAKE_BINARY_DIR}"
    DEPENDS app
)
