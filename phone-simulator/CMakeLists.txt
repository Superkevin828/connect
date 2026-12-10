add_executable(linkdrop-phone-simulator main.cpp)
target_link_libraries(linkdrop-phone-simulator PRIVATE linkdrop-core)
target_compile_options(linkdrop-phone-simulator PRIVATE -Wall -Wextra -Wpedantic)
