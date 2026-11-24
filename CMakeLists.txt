cmake_minimum_required(VERSION 3.20)

project(AIM
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(ai_engine
    src/main.cpp
)

target_include_directories(AIM PRIVATE include)

if(MSVC)
    target_compile_options(AIM PRIVATE
        /W4 /WX
    )
else()
    target_compile_options(AIM PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
endif()