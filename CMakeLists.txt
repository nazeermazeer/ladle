cmake_minimum_required(VERSION 3.15)
project(ladle LANGUAGES CXX OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(
    main 
    src/app.cpp
    src/capture.mm
    src/capture.h
)

# add ffmpeg library
find_package(FFMPEG REQUIRED)
target_compile_definitions(main PRIVATE __STDC_CONSTANT_MACROS)
target_include_directories(main PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(main PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(main PRIVATE ${FFMPEG_LIBRARIES}
    "-framework ScreenCaptureKit")

# add address sanitizer
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(main PRIVATE 
        -fsanitize=address 
        -fsanitize=undefined 
        -fno-omit-frame-pointer 
        -g
    )
    target_link_options(main PRIVATE 
        -fsanitize=address 
        -fsanitize=undefined
    )
endif()

# add spdlog logging library
include(FetchContent)
FetchContent_Declare(spdlog GIT_REPOSITORY https://github.com/gabime/spdlog.git GIT_TAG v1.17.0)
FetchContent_MakeAvailable(spdlog)
target_link_libraries(main PRIVATE spdlog::spdlog)