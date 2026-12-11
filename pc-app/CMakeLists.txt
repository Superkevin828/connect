find_package(Qt6 REQUIRED COMPONENTS Multimedia)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
    libavcodec
    libavutil
    libswresample
    libswscale
)

add_executable(linkdrop-pc
    main.cpp
    mainwindow.cpp
    mainwindow.h
    mirror_viewer.cpp
    mirror_viewer.h
    resources.qrc
)

target_link_libraries(linkdrop-pc PRIVATE
    linkdrop-core
    Qt6::Widgets
    Qt6::Multimedia
    PkgConfig::FFMPEG
)
target_compile_options(linkdrop-pc PRIVATE -Wall -Wextra -Wpedantic)
