cmake_minimum_required(VERSION 3.16)
project(hackmesh_linux C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# RadioLib core sources. Exclude src/hal/* — those are the platform HALs
# (Arduino / ESP-IDF / RPi-lgpio / Pico / Stm32); we provide our own (cm0_hal).
file(GLOB_RECURSE RADIOLIB_SRC CONFIGURE_DEPENDS
     "${CMAKE_SOURCE_DIR}/third_party/RadioLib/src/*.cpp")
list(FILTER RADIOLIB_SRC EXCLUDE REGEX "/src/hal/")

add_executable(hm-radio
  src/main.cpp
  src/cm0_hal.cpp
  src/meshdecode.cpp
  src/httpd.cpp
  "${CMAKE_SOURCE_DIR}/../src/meshcrypto.cpp"   # reused verbatim from hackmesh (portable)
  ${RADIOLIB_SRC}
)
target_include_directories(hm-radio PRIVATE
  "${CMAKE_SOURCE_DIR}/third_party/RadioLib/src"
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/../include"              # meshcrypto.h et al.
)
# Non-Arduino build: RadioLib detects the absence of ARDUINO and expects an
# external HAL, which we pass to the Module ctor.
target_compile_definitions(hm-radio PRIVATE RADIOLIB_LOW_LEVEL=1)
find_package(Threads REQUIRED)
# Static-link mbedcrypto so the device needs nothing installed at runtime.
target_link_libraries(hm-radio PRIVATE Threads::Threads -l:libmbedcrypto.a)

# --- Stage A: LVGL 8.4 + lv_drivers fbdev/evdev display-backend proof (lvtest) ---
# This is the Linux "board" display backend the shared screen.cpp will plug into.
file(GLOB_RECURSE LVGL_SRC CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/third_party/lvgl/src/*.c")
add_executable(lvtest
  src/lvtest.cpp
  ${LVGL_SRC}
  "${CMAKE_SOURCE_DIR}/third_party/lv_drivers/display/fbdev.c"
  "${CMAKE_SOURCE_DIR}/third_party/lv_drivers/indev/evdev.c"
)
target_include_directories(lvtest PRIVATE
  "${CMAKE_SOURCE_DIR}/third_party"
  "${CMAKE_SOURCE_DIR}/third_party/lvgl"
  "${CMAKE_SOURCE_DIR}/src"
)
target_compile_definitions(lvtest PRIVATE LV_CONF_INCLUDE_SIMPLE LV_DRV_CONF_INCLUDE_SIMPLE)

# --- Stage C: hm-screen — the shared firmware UI (screen.cpp) on the Linux board ---
file(GLOB OGPB_SRC CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/../src/ogpb/meshtastic/*.c")
set(NANOPB "${CMAKE_SOURCE_DIR}/../.pio/libdeps/tlora-pager/Nanopb")
set(GENPB  "${CMAKE_SOURCE_DIR}/../.pio/build/tlora-pager/nanopb/generated-src")
add_executable(hm-screen
  src/hm_screen_main.cpp
  "${CMAKE_SOURCE_DIR}/../src/screen.cpp"
  "${CMAKE_SOURCE_DIR}/../src/meshcrypto.cpp"
  platform/shims.cpp
  src/hm_stubs.cpp
  src/hm_core.cpp
  src/hm_tools.cpp
  src/hm_audio.cpp
  src/hm_gps.cpp
  src/radio_cm0.cpp
  src/cm0_hal.cpp
  "${CMAKE_SOURCE_DIR}/../src/uitask.cpp"
  # attack tools — crafted frames go to hm::bus -> radio_cm0 transmits
  "${CMAKE_SOURCE_DIR}/../tools/node_blast/node_blast.cpp"
  "${CMAKE_SOURCE_DIR}/../tools/impersonate/impersonate.cpp"
  "${CMAKE_SOURCE_DIR}/../tools/chat/chat.cpp"
  "${CMAKE_SOURCE_DIR}/../tools/covert/covert.cpp"
  "${CMAKE_SOURCE_DIR}/../tools/ghostack/ghostack.cpp"
  "${CMAKE_SOURCE_DIR}/../tools/routepoison/routepoison.cpp"
  "${CMAKE_SOURCE_DIR}/../tools/squat/squat.cpp"
  "${CMAKE_SOURCE_DIR}/../tools/trkill/trkill.cpp"
  ${RADIOLIB_SRC}
  "${CMAKE_SOURCE_DIR}/../src/nodedb.cpp"
  "${CMAKE_SOURCE_DIR}/../src/meshpkt.cpp"
  "${CMAKE_SOURCE_DIR}/../src/channels.cpp"
  "${CMAKE_SOURCE_DIR}/../src/config.cpp"
  "${CMAKE_SOURCE_DIR}/../src/control.cpp"
  "${CMAKE_SOURCE_DIR}/../src/hm_log.cpp"
  ${LVGL_SRC}
  "${CMAKE_SOURCE_DIR}/third_party/lv_drivers/display/fbdev.c"
  "${CMAKE_SOURCE_DIR}/third_party/lv_drivers/indev/evdev.c"
  "${CMAKE_SOURCE_DIR}/../src/hm_font.c"
  "${CMAKE_SOURCE_DIR}/../src/hm_font_big.c"
  "${CMAKE_SOURCE_DIR}/../src/hm_splash.c"
  "${NANOPB}/pb_encode.c" "${NANOPB}/pb_decode.c" "${NANOPB}/pb_common.c"
  "${GENPB}/hackmesh.pb.c"
  ${OGPB_SRC}
)
target_include_directories(hm-screen PRIVATE
  platform src ../include ../src ../tools ../src/ogpb
  third_party/lvgl third_party third_party/RadioLib/src "${NANOPB}" "${GENPB}")
target_compile_definitions(hm-screen PRIVATE
  HAS_SCREEN HACKMESH_BOARD_LINUX HACKMESH_LINUX
  LV_CONF_INCLUDE_SIMPLE LV_DRV_CONF_INCLUDE_SIMPLE)
target_link_libraries(hm-screen PRIVATE Threads::Threads -l:libmbedcrypto.a)
