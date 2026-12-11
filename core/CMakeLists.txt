add_library(linkdrop-core STATIC
    src/settings.cpp
    src/identity.cpp
    src/crypto.cpp
    src/framing.cpp
    src/peers.cpp
    src/netinfo.cpp
    src/desktop_notifier.cpp
    src/platform.cpp
    src/udp_discovery.cpp
    src/avahi_discovery.cpp
    src/bluetooth.cpp
    src/file_transfer.cpp
    src/mirror/mirror_receiver.cpp
    src/channel.cpp
    src/peer_session.cpp
    src/engine.cpp
    include/linkdrop/avahi_discovery.h
    include/linkdrop/bluetooth.h
    include/linkdrop/channel.h
    include/linkdrop/constants.h
    include/linkdrop/crypto.h
    include/linkdrop/engine.h
    include/linkdrop/file_transfer.h
    include/linkdrop/framing.h
    include/linkdrop/identity.h
    include/linkdrop/mirror/mirror_receiver.h
    include/linkdrop/netinfo.h
    include/linkdrop/peer_session.h
    include/linkdrop/peers.h
    include/linkdrop/platform.h
    include/linkdrop/settings.h
    include/linkdrop/udp_discovery.h
    src/desktop_notifier.h
)

target_include_directories(linkdrop-core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(linkdrop-core
    PUBLIC Qt6::Core Qt6::Network Qt6::DBus
    PRIVATE Qt6::Gui OpenSSL::SSL OpenSSL::Crypto PkgConfig::AVAHI
)

target_compile_options(linkdrop-core PRIVATE -Wall -Wextra -Wpedantic)

set_target_properties(linkdrop-core PROPERTIES POSITION_INDEPENDENT_CODE ON)
