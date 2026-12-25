# Wraps a text file in a C++ raw string literal: cmake -DIN=page.html -DOUT=page.inc -P embed.cmake
file(READ "${IN}" TEXT)
file(WRITE "${OUT}" "R\"HUEPNR(${TEXT})HUEPNR\"")
