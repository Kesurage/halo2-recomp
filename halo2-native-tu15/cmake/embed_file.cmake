# cmake -DIN=<file> -DOUT=<header> -DNAME=<symbol> -P embed_file.cmake
# Writes <header> with the file as a byte array: the dedicated server carries its web page and profile template
# and writes them back when they are missing (h2_server.c, 2026-12-15).
file(READ "${IN}" hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," arr "${hex}")
file(WRITE "${OUT}.tmp" "/* generated from ${IN} by cmake/embed_file.cmake */\nstatic const unsigned char ${NAME}[] = {${arr}};\n")
file(COPY_FILE "${OUT}.tmp" "${OUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUT}.tmp")
