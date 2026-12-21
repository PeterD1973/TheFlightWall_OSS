#pragma once

/*
Purpose: Read one element at a time from a big JSON array arriving on a stream.

tar1090's aircraft.json lists every aircraft it tracks (50-60 here, hundreds near a
busy airport), and the fetcher used to parse the whole array into one JsonDocument
before it looked at a single position: ~15 KB, grown in large reallocs, every five
seconds, only to throw most of it away on the radius test.  This reads the array
element by element into one small reused document instead, so the peak is a single
aircraft.

Usage:
    JsonArrayStream::seekArray(stream, "aircraft");           // positions after '['
    JsonDocument el;
    JsonArrayStream::Next n;
    bool first = true;
    while ((n = JsonArrayStream::nextElement(stream, el, filter, first)) == Next::Element) {
        first = false;
        ... use el.as<JsonObject>() ...
    }
    // n == Next::End: array closed.  Next::Error: truncated or malformed.

Works on an Arduino Stream on the device and a std::istream in host tests.  It never
needs a one-byte push-back (a plain Stream's peek() does not wait for data), which is
why the separator after each element is consumed here, not left for the parser.
*/

#include <ArduinoJson.h>
#include <string.h>
#ifndef ARDUINO
#include <istream>
#endif

namespace JsonArrayStream
{
enum class Next { Element, End, Error };

#ifdef ARDUINO
// readBytes honours the stream's timeout; read() would return -1 the moment the
// network buffer is momentarily empty and look like end-of-input.
inline int readByte(Stream &s)
{
    char c;
    return s.readBytes(&c, 1) == 1 ? (unsigned char)c : -1;
}
#else
inline int readByte(std::istream &s)
{
    const int c = s.get();
    return s ? c : -1;
}
#endif

inline bool isSpace(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// Scans forward to the '[' that follows  "key"  :  and leaves the stream just after
// it.  Tolerates whitespace around the colon (some readsb builds pad their JSON) and
// ignores the same text used as a value.  Returns false if the stream ends first.
template <class S>
bool seekArray(S &s, const char *key)
{
    const size_t n = strlen(key);
    size_t m = 0;   // 0: outside a candidate; 1: saw '"'; k+1: matched k key chars
    for (;;)
    {
        int c = readByte(s);
        if (c < 0) return false;

        if (m == 0)
        {
            if (c == '"') m = 1;
            continue;
        }
        if (m <= n)
        {
            if (c == (unsigned char)key[m - 1]) ++m;
            else m = (c == '"') ? 1 : 0;
            continue;
        }
        // All of the key matched; now it must be closed by a quote.
        if (c != '"')
        {
            m = 0;
            continue;
        }
        int d;
        do d = readByte(s); while (isSpace(d));
        if (d == ':')
        {
            do d = readByte(s); while (isSpace(d));
            if (d == '[') return true;
        }
        if (d < 0) return false;
        m = (d == '"') ? 1 : 0;   // it was a value or another key: keep scanning
    }
}

// Reads the next element of the array into `doc` (cleared first), applying `filter`.
// Pass first=true for the first call after seekArray so an empty array "[]" reads as
// End rather than an error.
template <class S, class Doc, class Filter>
Next nextElement(S &s, Doc &doc, const Filter &filter, bool first)
{
    if (!first)
    {
        int c;
        do c = readByte(s); while (isSpace(c));
        if (c == ']') return Next::End;
        if (c != ',') return Next::Error;   // includes end of stream mid-array
    }

    doc.clear();
    const DeserializationError err =
        deserializeJson(doc, s, DeserializationOption::Filter(filter));
    if (err)
    {
        // "[]" (possibly with spaces): the parser meets ']' where it wanted a value.
        if (first && err == DeserializationError::InvalidInput) return Next::End;
        return Next::Error;
    }
    // A filtered parse can "succeed" on the ']' of an empty array and leave a null
    // document; an aircraft is always an object.
    if (!doc.template is<JsonObject>())
        return first ? Next::End : Next::Error;
    return Next::Element;
}
}  // namespace JsonArrayStream
