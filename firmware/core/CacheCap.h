#pragma once
/*
Purpose: Keep a map of cached entries from growing without bound.

The enriched-flight cache is keyed by callsign and each entry is a dozen small Strings, so a
busy tar1090 feed fills it with hundreds of tiny allocations that scatter through the heap.
The ESP32's 8-bit heap is ~50 KB at best, and a TLS session needs two 16.8 KB blocks, so what
matters is not the bytes but the holes: after about half an hour the largest free block was
under 17 KB and every enrichment lookup failed with "SSL - Memory allocation failed".

makeRoom() is called before inserting.  When the map already holds `cap` entries it removes the
least recently SEEN ones until there is room for one more.  Overwriting a key that is already
present never evicts anything.

Least recently seen, not soonest to expire: a flight with no route is cached for only 5 minutes
against 30 for a good one, so "soonest to expire" threw out exactly those entries first, often
seconds after storing them, and the flight overhead was looked up again (two TLS handshakes) every
few cycles.  Entries for aircraft that have left range stop being touched and age out instead.
The caller sets `lastSeenMs = now` on insert and on every cache hit.

Entries need `lastSeenMs` and `expiryMs`.  Comparisons are wrap-safe, so they keep working after
millis() wraps at 49 days.  Equal ages: the entry nearer expiry goes first.
*/

#include <cstddef>
#include <cstdint>

namespace CacheCap
{
    template <class Map, class Key>
    inline size_t makeRoom(Map &m, const Key &incoming, size_t cap, unsigned long nowMs)
    {
        size_t removed = 0;
        if (cap == 0 || m.find(incoming) != m.end())
            return 0;
        while (m.size() >= cap)
        {
            auto victim = m.begin();
            uint32_t victimAge = (uint32_t)nowMs - (uint32_t)victim->second.lastSeenMs;
            int32_t  victimLeft = (int32_t)((uint32_t)victim->second.expiryMs - (uint32_t)nowMs);
            for (auto it = m.begin(); it != m.end(); ++it)
            {
                const uint32_t age = (uint32_t)nowMs - (uint32_t)it->second.lastSeenMs;
                const int32_t  left = (int32_t)((uint32_t)it->second.expiryMs - (uint32_t)nowMs);
                if (age > victimAge || (age == victimAge && left < victimLeft))
                {
                    victim = it;
                    victimAge = age;
                    victimLeft = left;
                }
            }
            m.erase(victim);
            ++removed;
        }
        return removed;
    }
}
