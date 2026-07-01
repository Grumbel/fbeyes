cmake_minimum_required(VERSION 3.16)
project(fbeyes C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_C_FLAGS_RELEASE "-O2")

add_executable(fbeyes fbeyes.c)

target_link_libraries(fbeyes m)

target_compile_options(fbeyes PRIVATE -Wall -Wextra)

# fbdev/VT ioctls are Linux-only.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(WARNING "fbeyes uses Linux-specific framebuffer/VT ioctls; "
                   "it will not build/run correctly on ${CMAKE_SYSTEM_NAME}.")
endif()

install(TARGETS fbeyes RUNTIME DESTINATION bin)
