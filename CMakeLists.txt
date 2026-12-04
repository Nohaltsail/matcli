cmake_minimum_required(VERSION 3.15)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

PROJECT(matcli)

include_directories(${CMAKE_SOURCE_DIR}/include)

file(GLOB_RECURSE SOURCES "src/*.cpp")

add_executable(matcli ${SOURCES})

# 无任何外部依赖:MATLAB Engine(libeng.dll/libmx.dll)在运行时动态加载,
# 构建机不需要安装 MATLAB。
#
# 纯静态编译(MinGW):libgcc / libstdc++ / winpthread 全部静态链入,
# 产物只依赖 Windows 系统 DLL(KERNEL32 / msvcrt / ole32 / oleaut32),
# 可直接分发单文件 exe。
if(WIN32)
    # COM(ole32/oleaut32)仅用于探测/附着运行中的 MATLAB automation server
    target_link_libraries(matcli PRIVATE ole32 oleaut32)
    if(MINGW)
        target_link_options(matcli PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()

set_target_properties(matcli PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
