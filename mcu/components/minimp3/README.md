# minimp3

Put `minimp3.h` from https://github.com/lieff/minimp3 in this folder
(it's a single header file, public domain / CC0). Nothing else is needed.

Users of the decoder include "minimp3.h" without MINIMP3_IMPLEMENTATION;
the implementation is compiled once in minimp3_impl.c.
