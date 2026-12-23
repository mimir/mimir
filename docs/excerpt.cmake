# Cuts FILE down to what a doc page shows.
# MODE `asm` drops assembler directives, `extern` keeps everything from the first `extern`, and `run` drops lit's `RUN:` lines.
# The file is processed as one string, since a list of its lines would split at every `;`.
file(READ "${FILE}" text)
if(MODE STREQUAL "asm")
    string(REGEX REPLACE "(^|\n)[ \t]*\\.[^\n]*" "" text "${text}")
elseif(MODE STREQUAL "extern")
    string(FIND "${text}" "\nextern " pos)
    math(EXPR pos "${pos} + 1")
    string(SUBSTRING "${text}" ${pos} -1 text)
else()
    string(REGEX REPLACE "(^|\n)// RUN:[^\n]*" "" text "${text}")
endif()
string(STRIP "${text}" text)
file(WRITE "${FILE}" "${text}\n")
