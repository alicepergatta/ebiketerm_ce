cmake_minimum_required(VERSION 3.16)
find_program(PYTHON_CMD NAMES python3 python REQUIRED)
execute_process(
    COMMAND "${PYTHON_CMD}" "${CMAKE_CURRENT_LIST_DIR}/../scripts/version_bump.py" "display"
)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../proto")
if(DEFINED ENV{EBT_OVERLAY_DIR} AND EXISTS "$ENV{EBT_OVERLAY_DIR}")
    list(APPEND EXTRA_COMPONENT_DIRS "$ENV{EBT_OVERLAY_DIR}")
else()
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../edition")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# щоб lvgl (у managed_components) знайшов наш lv_conf.h у main/
add_compile_definitions(LV_CONF_INCLUDE_SIMPLE)
set(CMAKE_C_FLAGS   "${CMAKE_C_FLAGS} -I\"${CMAKE_SOURCE_DIR}/main\"")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -I\"${CMAKE_SOURCE_DIR}/main\"")

project(ebiketerm_display)

add_custom_target(copy_named_bin ALL
    COMMAND "${PYTHON_CMD}" "${CMAKE_CURRENT_LIST_DIR}/../scripts/copy_named_bin.py" "display" "${CMAKE_BINARY_DIR}"
    DEPENDS app
)