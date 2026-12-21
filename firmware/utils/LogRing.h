#pragma once

/*
Purpose: A byte-bounded ring of log lines for the web log panel.

The previous log kept a std::deque<String>: 150 separate heap blocks, each with a
timestamp prefix, rewritten about eleven times a second.  That is ~15-25 KB of heap
split into small pieces that never coalesced, and it was a large part of why TLS could
not find two 16.8 KB blocks.  This ring owns ONE block, allocated once at boot, and a
line never costs the heap anything after that.

Each entry is a 2-byte little-endian length followed by that many bytes.  Lines carry
sequence numbers (like the old deque) so a client can ask for "everything after N".

No Arduino or FreeRTOS dependencies, so it is unit-tested on the host.  Locking is the
caller's job (TelnetLogger holds its mutex around every call).
*/

#include <stddef.h>
#include <stdint.h>
#include <string.h>

class LogRing
{
public:
    // Longest stored line, timestamp included.  Longer ones are cut (Serial still
    // gets the whole line).
    static constexpr size_t kMaxLine = 256;

    // Does not take ownership of `storage`.
    // A null `storage` (allocation failed) makes a zero-capacity ring that drops lines.
    LogRing(char *storage, size_t capacity) : _buf(storage), _cap(storage ? capacity : 0) {}

    // Appends prefix+body as one line, evicting the oldest lines to make room.
    void push(const char *prefix, size_t prefixLen, const char *body, size_t bodyLen)
    {
        if (_cap < 4) return;
        if (prefixLen > kMaxLine) prefixLen = kMaxLine;
        if (bodyLen > kMaxLine - prefixLen) bodyLen = kMaxLine - prefixLen;
        size_t len = prefixLen + bodyLen;
        if (len + 2 > _cap) len = _cap - 2;
        if (prefixLen > len) prefixLen = len;
        if (bodyLen > len - prefixLen) bodyLen = len - prefixLen;

        while (_cap - _used < len + 2 && _count > 0)
            dropOldest();

        size_t at = (_head + _used) % _cap;
        const uint8_t hdr[2] = {(uint8_t)(len & 0xFF), (uint8_t)(len >> 8)};
        at = copyIn(at, (const char *)hdr, 2);
        at = copyIn(at, prefix, prefixLen);
        copyIn(at, body, bodyLen);
        _used += len + 2;
        ++_count;
        ++_seqNext;
    }

    void push(const char *body, size_t bodyLen) { push(nullptr, 0, body, bodyLen); }

    // Sequence number of the oldest retained line / of the next line to be written.
    uint32_t baseSeq() const { return _seqNext - (uint32_t)_count; }
    uint32_t nextSeq() const { return _seqNext; }
    size_t   lineCount() const { return _count; }
    size_t   bytesUsed() const { return _used; }
    size_t   capacity() const { return _cap; }

    // Copies the line numbered `seq` (clamped up to the oldest retained one) into
    // out (at most outLen-1 bytes, then NUL-terminated).  On success returns true and
    // sets `readSeq` to the line actually read, so the caller continues from
    // readSeq + 1.  Returns false when there is no line at or after `seq`.
    bool read(uint32_t seq, char *out, size_t outLen, size_t &len, uint32_t &readSeq) const
    {
        if (outLen == 0) return false;
        const uint32_t base = baseSeq();
        if ((int32_t)(seq - base) < 0) seq = base;       // fell off the back: skip ahead
        if ((int32_t)(seq - _seqNext) >= 0) return false;  // nothing newer

        // Entries are variable length, so walk from the oldest.  At most a few
        // dozen hops: cheap next to the network write that follows.
        size_t off = _head;
        for (uint32_t s = base; s != seq; ++s)
            off = (off + 2 + entryLen(off)) % _cap;

        const size_t n = entryLen(off);
        const size_t take = n < outLen - 1 ? n : outLen - 1;
        copyOut((off + 2) % _cap, out, take);
        out[take] = '\0';
        len = take;
        readSeq = seq;
        return true;
    }

private:
    char  *_buf;
    size_t _cap;
    size_t _head = 0;       // offset of the oldest entry's length header
    size_t _used = 0;       // bytes held, headers included
    size_t _count = 0;      // entries held
    uint32_t _seqNext = 0;  // sequence number of the next line pushed

    size_t entryLen(size_t off) const
    {
        return (size_t)(uint8_t)_buf[off] | ((size_t)(uint8_t)_buf[(off + 1) % _cap] << 8);
    }

    void dropOldest()
    {
        const size_t n = 2 + entryLen(_head);
        _head = (_head + n) % _cap;
        _used -= n;
        --_count;
    }

    // Copy with wrap-around; return the offset just past the copied bytes.
    size_t copyIn(size_t at, const char *src, size_t n)
    {
        if (n == 0) return at;
        const size_t first = (_cap - at < n) ? _cap - at : n;
        memcpy(_buf + at, src, first);
        if (first < n) memcpy(_buf, src + first, n - first);
        return (at + n) % _cap;
    }

    void copyOut(size_t at, char *dst, size_t n) const
    {
        if (n == 0) return;
        const size_t first = (_cap - at < n) ? _cap - at : n;
        memcpy(dst, _buf + at, first);
        if (first < n) memcpy(dst + first, _buf, n - first);
    }
};
