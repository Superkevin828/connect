add_executable(linkdrop-pc
    main.cpp
    mainwindow.cpp
    mainwindow.h
)

target_link_libraries(linkdrop-pc PRIVATE linkdrop-core Qt6::Widgets)
target_compile_options(linkdrop-pc PRIVATE -Wall -Wextra -Wpedantic)
