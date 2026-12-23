cmake_minimum_required(VERSION 3.21)
project(ShopifyMigrator VERSION 1.0.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

# Qt's MinGW build matches CLion's bundled compiler. Pass -DCMAKE_PREFIX_PATH=... to use another one.
if (NOT CMAKE_PREFIX_PATH)
    set(CMAKE_PREFIX_PATH "C:/Qt/6.12.1/mingw_64")
endif ()
find_package(Qt6 REQUIRED COMPONENTS Widgets Network Test)

add_library(core STATIC
        src/Store.cpp include/Store.h
        src/ShopifyClient.cpp include/ShopifyClient.h
        src/ProductCopier.cpp include/ProductCopier.h
        src/StoreDialog.cpp include/StoreDialog.h
        src/MainWindow.cpp include/MainWindow.h
        include/Queries.h)
target_include_directories(core PUBLIC include)
target_compile_options(core PRIVATE -Wall -Wextra)
target_link_libraries(core PUBLIC Qt6::Widgets Qt6::Network crypt32 bcrypt)

add_executable(ShopifyMigrator WIN32 src/main.cpp resources/app.rc)
target_link_libraries(ShopifyMigrator PRIVATE core)

add_executable(tests tests/tests.cpp tests/FakeShopify.h)
target_link_libraries(tests PRIVATE core Qt6::Test)

# Put the Qt and compiler DLLs next to the executables so they start from CLion or Explorer.
get_filename_component(COMPILER_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)
add_custom_command(TARGET tests POST_BUILD
        COMMAND "$<TARGET_FILE:Qt6::windeployqt>" --no-translations --no-compiler-runtime
        --no-opengl-sw --no-system-d3d-compiler "$<TARGET_FILE:tests>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${COMPILER_BIN}/libstdc++-6.dll" "${COMPILER_BIN}/libgcc_s_seh-1.dll"
        "${COMPILER_BIN}/libwinpthread-1.dll" "$<TARGET_FILE_DIR:tests>"
        VERBATIM)
# The app needs a subset of what the tests need, and both land in the same folder.
add_dependencies(ShopifyMigrator tests)

enable_testing()
foreach (suite stores client copier window)
    add_test(NAME ${suite} COMMAND tests ${suite})
endforeach ()
