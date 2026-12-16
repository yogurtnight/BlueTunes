# minimp3

`minimp3.h` is the single-header MP3 decoder from https://github.com/lieff/minimp3
(public domain, CC0 1.0), included unmodified. The build makes a patched copy that
moves the decoder's working memory off the stack (see CMakeLists.txt).

Users of the decoder include "minimp3.h" without MINIMP3_IMPLEMENTATION;
the implementation is compiled once in minimp3_impl.c.
