/*
Purpose: Fit a name into a fixed number of characters.
See NameFit.h for the contract and why only two-word names are abbreviated.
*/
#include "core/NameFit.h"
#include <string.h>

bool abbreviateName(const char *name, size_t maxChars, char *out, size_t outSize)
{
    if (out == nullptr || outSize == 0)
        return false;
    out[0] = '\0';
    if (name == nullptr)
        return false;

    const size_t len = strlen(name);
    if (len <= maxChars)
    {
        if (len + 1 > outSize)
            return false;
        memcpy(out, name, len + 1);
        return true;
    }

    // Exactly two words: one space, with a letter on each side of it.
    const char *space = strchr(name, ' ');
    if (space == nullptr || space == name || space[1] == '\0' ||
        strchr(space + 1, ' ') != nullptr)
        return false;

    const char  *surname = space + 1;
    const size_t abbrLen = 3 + strlen(surname);          // "T" + ". " + surname
    if (abbrLen > maxChars || abbrLen + 1 > outSize)
        return false;

    out[0] = name[0];
    out[1] = '.';
    out[2] = ' ';
    strcpy(out + 3, surname);
    return true;
}
