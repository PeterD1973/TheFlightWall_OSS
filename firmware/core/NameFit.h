#pragma once
/*
Purpose: Fit a name into a fixed number of characters, with no dependency on
Arduino so it can be tested on a host compiler.

The radar's detail column has only 10 characters, and "Taylor Swift" is 12.
Plain truncation gives "Taylor ...", which loses the part that identifies the
name.  A first initial and surname — "T. Swift" — keeps it.

Only two-word names are abbreviated.  Taking the last word of a longer name
would produce something that reads as a different name altogether: "Kim
Kardashian West" would become "K. West".  A name that cannot be safely
abbreviated is left for the caller to truncate.
*/

#include <stddef.h>

// Writes into out (NUL-terminated) and returns true when `name` either already
// fits in maxChars, or is two words whose "I. Surname" form does.  Returns false,
// leaving out empty, when neither applies — truncate the original in that case.
// outSize is the size of out, including room for the terminator.
bool abbreviateName(const char *name, size_t maxChars, char *out, size_t outSize);
