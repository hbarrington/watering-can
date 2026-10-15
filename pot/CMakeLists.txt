cmake_minimum_required(VERSION 3.16)

# Shared with src/ -- components living outside both projects' own
# component trees (currently just http_json and mdns_setup). Must be set
# before project.cmake runs the component search.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(watering_can_pot)
