cmake_minimum_required(VERSION 3.10)
project(huepnr VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(TCL REQUIRED)
find_package(Threads REQUIRED)

# The layout viewer is compiled in as a string.
set(VIEWER_INC ${CMAKE_BINARY_DIR}/gen/viewer.inc)
add_custom_command(OUTPUT ${VIEWER_INC}
  COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_SOURCE_DIR}/src/ui/viewer.html -DOUT=${VIEWER_INC} -P ${CMAKE_SOURCE_DIR}/tools/embed.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/src/ui/viewer.html ${CMAKE_SOURCE_DIR}/tools/embed.cmake)

file(GLOB_RECURSE HUEPNR_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/*.cpp)
add_executable(huepnr ${HUEPNR_SOURCES} ${VIEWER_INC})
target_include_directories(huepnr PRIVATE src ${TCL_INCLUDE_PATH} ${CMAKE_BINARY_DIR}/gen)
target_compile_definitions(huepnr PRIVATE HUEPNR_VERSION="${PROJECT_VERSION}")
target_compile_options(huepnr PRIVATE -Wall -Wextra)
target_link_libraries(huepnr PRIVATE ${TCL_LIBRARY} Threads::Threads)

install(TARGETS huepnr RUNTIME DESTINATION bin)

enable_testing()
add_test(NAME regression COMMAND ${CMAKE_SOURCE_DIR}/test/run.sh $<TARGET_FILE:huepnr>)
