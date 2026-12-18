# lcdserverhub.cmake: for a game server's CMake build (include() it). It gives
#   LCDSERVERHUB_DIR      this folder (add it to the include path for lcd_hub.h)
#   LCDSERVERHUB_SOURCES  lcd_hub.c (the screen's hardware and the hub client) and lcd_hub_main.c (the hub itself, so the
#                         server can also run it: call lcd_hub_main() when started as "lcd-hub" or with --lcd-hub)
# and the target lcd-hub, the hub on its own (no libraries), for /usr/local/bin/lcd-hub.
get_filename_component(LCDSERVERHUB_DIR "${CMAKE_CURRENT_LIST_DIR}" ABSOLUTE)
set(LCDSERVERHUB_SOURCES ${LCDSERVERHUB_DIR}/lcd_hub.c ${LCDSERVERHUB_DIR}/lcd_hub_main.c)
if(NOT TARGET lcd-hub)
    add_executable(lcd-hub ${LCDSERVERHUB_SOURCES})
    target_compile_definitions(lcd-hub PRIVATE LCD_HUB_STANDALONE=1)
    target_compile_options(lcd-hub PRIVATE -Wall $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>)   # names are cut on purpose
    target_link_libraries(lcd-hub PRIVATE m pthread)
endif()
