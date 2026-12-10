# cmake_minimum_required(VERSION 3.10)
# project(Tinywebserver)


# set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# SET(CMAKE_CXX_FLAGS "-g -Wall -Werror -std=c++20")
# set(CMAKE_CXX_COMPILER "g++")


# SET(CMAKE_CXX_FLAGS "-O2 -Wall -std=c++14")
# set (EXECUTABLE_OUTPUT_PATH ${PROJECT_SOURCE_DIR}/build/test/)
# aux_source_directory(src SRC_LIST1)

# add_executable(Tinywebserver  ${SRC_LIST1} )
# target_include_directories(Tinywebserver PRIVATE  
#       ${PROJECT_SOURCE_DIR}/buffer 
#       ${PROJECT_SOURCE_DIR}/log
#       ${PROJECT_SOURCE_DIR}/Pool 
#       ${PROJECT_SOURCE_DIR}/server
#       ${PROJECT_SOURCE_DIR}/http
#        ${PROJECT_SOURCE_DIR}/timer
#       )
#       target_link_libraries(Tinywebserver PRIVATE
#     pthread  # 线程库
#     mysqlclient  # MySQL客户端库，解决mysql_*函数未定义
#     argon2  # Argon2id密码哈希
# )
cmake_minimum_required(VERSION 3.10)
project(Tinywebserver)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TINYWEB_BUILD_SERVER "Build the Tinyweb HTTP server" ON)

set(FILE_ROUTER_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/file_router.cpp")
add_library(tinyweb_file_router STATIC "${FILE_ROUTER_SOURCE}")
target_include_directories(tinyweb_file_router PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/server")
target_compile_definitions(tinyweb_file_router PRIVATE
    TINYWEB_PROJECT_ROOT="${CMAKE_CURRENT_SOURCE_DIR}"
)

if(TINYWEB_BUILD_SERVER)
    find_package(OpenSSL REQUIRED)

    file(GLOB SRC_LIST "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
    list(REMOVE_ITEM SRC_LIST "${FILE_ROUTER_SOURCE}")
    add_executable(Tinywebserver ${SRC_LIST})

    target_include_directories(Tinywebserver PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/buffer
        ${CMAKE_CURRENT_SOURCE_DIR}/log
        ${CMAKE_CURRENT_SOURCE_DIR}/Pool
        ${CMAKE_CURRENT_SOURCE_DIR}/server
        ${CMAKE_CURRENT_SOURCE_DIR}/http
        ${CMAKE_CURRENT_SOURCE_DIR}/timer
    )

    target_link_libraries(Tinywebserver PRIVATE
        tinyweb_file_router
        pthread
        mysqlclient
        argon2
        hiredis
        OpenSSL::Crypto
    )
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Threads REQUIRED)
    add_executable(file_router_test tests/file_router_test.cpp)
    target_link_libraries(file_router_test PRIVATE tinyweb_file_router Threads::Threads)

    add_test(NAME file_router.default
        COMMAND file_router_test default "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME file_router.from_source
        COMMAND file_router_test default "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME file_router.from_tmp
        COMMAND file_router_test default "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(file_router.default file_router.from_source file_router.from_tmp
        PROPERTIES ENVIRONMENT "TINYWEB_ROOT=")
    set_tests_properties(file_router.from_source
        PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(file_router.from_tmp PROPERTIES WORKING_DIRECTORY "/tmp")

    foreach(case override relative missing missing_resources runtime_directory
                 keys filenames symlinks concurrent)
        add_test(NAME file_router.${case} COMMAND file_router_test "${case}")
    endforeach()
endif()
