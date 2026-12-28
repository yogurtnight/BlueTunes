#pragma once

// Artists are sorted by last name ("Swift, Taylor"), bands as they are. Song
// tags don't say which one an artist is: it's looked up in the built-in list
// (tools/artists), or guessed from the first name and typical band words.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { kArtistSort_Size = 80 };

// The name an artist is sorted by when nothing else says so.
void ArtistSort_Guess(const char *pName, char *pOut, size_t OutSize);

// Last name first, whoever it is. false: there's nothing to swap.
bool ArtistSort_LastFirst(const char *pName, char *pOut, size_t OutSize);

// A line of the list or of the card's file: "person: Name" or "band: Name".
// Changes the line. false: something else (a comment, an empty line).
bool ArtistSort_ParseLine(char *pLine, const char **ppName, bool *pPerson);

// Changes when the built-in list or names do.
uint32_t ArtistSort_Version(void);
