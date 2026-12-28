// Which name an artist is sorted by.
#include "artist_sort.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int Bad;
static void Is(const char *pName, const char *pWant)
{
    char Out[kArtistSort_Size];
    ArtistSort_Guess(pName, Out, sizeof(Out));
    if (strcmp(Out, pWant) == 0) return;
    printf("%s -> %s, not %s\n", pName, Out, pWant);
    ++Bad;
}
#define SAME(x) Is(x, x)

int main(void)
{
    Is("Taylor Swift", "Swift, Taylor"); Is("taylor swift", "swift, taylor"); Is("Taylor Swift feat. Ed Sheeran", "Swift, Taylor feat. Ed Sheeran");
    Is("Kate Bush", "Bush, Kate"); Is("Tatsuro Yamashita", "Yamashita, Tatsuro"); Is("Lana Del Rey", "Del Rey, Lana");
    Is("Ludwig van Beethoven", "Beethoven, Ludwig van"); Is("Wolfgang Amadeus Mozart", "Mozart, Wolfgang Amadeus");
    Is("Mary J. Blige", "Blige, Mary J."); Is("B.B. King", "King, B.B."); Is("J. Cole", "Cole, J."); Is("Olivia Newton-John", "Newton-John, Olivia");
    Is("Harry Connick, Jr.", "Connick, Harry, Jr."); Is("Sammy Davis Jr.", "Davis, Sammy Jr."); Is("Elvis Presley", "Presley, Elvis");
    Is("Van Morrison", "Morrison, Van"); Is("Engelbert Humperdinck", "Humperdinck, Engelbert"); Is("Irene Cara", "Cara, Irene");
    SAME("Pink Floyd"); SAME("The Beatles"); SAME("ABBA"); SAME("Green Day"); SAME("Red Velvet"); SAME("Good Kid"); SAME("Bee Gees");
    SAME("Bob Crosby and the Bobcats"); SAME("Bob Marley & The Wailers"); SAME("Earth, Wind & Fire"); SAME("Dave Matthews Band"); SAME("Jethro Tull");
    SAME("Jimmy Eat World"); SAME("Alice In Chains"); SAME("GAME FREAK"); SAME("VST & Company"); SAME("Swift, Taylor"); SAME("Beyonc\xC3\xA9");
    SAME("Tyler, The Creator"); SAME("Eve 6"); SAME("R.E.M."); SAME("T. Rex"); SAME("Black Sabbath"); SAME("Van Halen"); SAME(""); SAME(" "); SAME("Chance the Rapper");
    SAME("\xE5\xB1\xB1\xE4\xB8\x8B\xE9\x81\x94\xE9\x83\x8E"); SAME("Sam"); SAME("The Beach Boys"); SAME("Various Artists");
    assert(Bad == 0);

    char Out[kArtistSort_Size];
    assert(ArtistSort_LastFirst("Bob Marley & The Wailers", Out, sizeof(Out)) && strcmp(Out, "Marley, Bob & The Wailers") == 0);
    assert(ArtistSort_LastFirst("Zyx Qwerty", Out, sizeof(Out)) && strcmp(Out, "Qwerty, Zyx") == 0);
    assert(!ArtistSort_LastFirst("ABBA", Out, sizeof(Out)) && !ArtistSort_LastFirst("", Out, sizeof(Out)) && !ArtistSort_LastFirst("Swift, Taylor", Out, sizeof(Out)));

    const char *pName;
    bool Person;
    char a[] = "Person:  Taylor Swift \r\n", b[] = "\xEF\xBB\xBF" "band: Pink Floyd", c[] = "# band: x", d[] = "band:  \n", e[] = "", f[] = "\xEF";
    assert(ArtistSort_ParseLine(a, &pName, &Person) && Person && strcmp(pName, "Taylor Swift") == 0);
    assert(ArtistSort_ParseLine(b, &pName, &Person) && !Person && strcmp(pName, "Pink Floyd") == 0);
    assert(!ArtistSort_ParseLine(c, &pName, &Person) && !ArtistSort_ParseLine(d, &pName, &Person) && !ArtistSort_ParseLine(e, &pName, &Person));
    assert(!ArtistSort_ParseLine(f, &pName, &Person));
    puts("PASS: artists by last name, bands as they are");
    return 0;
}
