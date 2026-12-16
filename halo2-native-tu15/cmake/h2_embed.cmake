# h2_embed(<target> <halo2-native-tu15 dir>): the server's web page and profile template built into <target>
# (h2_server.c includes h2_embed_webui.h / h2_embed_profile.h and writes them back when the files are missing).
# Every build that compiles h2_server.c needs it: the Linux game and Android do too.
function(h2_embed TARGET ROOT)
    set(dir ${CMAKE_BINARY_DIR}/embed)
    add_custom_command(OUTPUT ${dir}/h2_embed_webui.h
        COMMAND ${CMAKE_COMMAND} -DIN=${ROOT}/src/webui/index.html -DOUT=${dir}/h2_embed_webui.h -DNAME=h2_embed_webui
                -P ${ROOT}/cmake/embed_file.cmake
        DEPENDS ${ROOT}/src/webui/index.html ${ROOT}/cmake/embed_file.cmake)
    add_custom_command(OUTPUT ${dir}/h2_embed_profile.h
        COMMAND ${CMAKE_COMMAND} -DIN=${ROOT}/linux-server/docker/profile-template/profile -DOUT=${dir}/h2_embed_profile.h
                -DNAME=h2_embed_profile -P ${ROOT}/cmake/embed_file.cmake
        DEPENDS ${ROOT}/linux-server/docker/profile-template/profile ${ROOT}/cmake/embed_file.cmake)
    file(MAKE_DIRECTORY ${dir})
    target_sources(${TARGET} PRIVATE ${dir}/h2_embed_webui.h ${dir}/h2_embed_profile.h)
    target_include_directories(${TARGET} PRIVATE ${dir})
endfunction()
