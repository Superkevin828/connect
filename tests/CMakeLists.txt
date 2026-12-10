add_executable(tst_linkdrop tst_linkdrop.cpp)
target_link_libraries(tst_linkdrop PRIVATE linkdrop-core Qt6::Test)
target_compile_options(tst_linkdrop PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME linkdrop-core COMMAND tst_linkdrop)
