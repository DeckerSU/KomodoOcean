#ifndef KOMODO_MINERPUBKEYCACHE_H
#define KOMODO_MINERPUBKEYCACHE_H

#include "uint256.h"

#include <array>
#include <cstddef>
#include <cstdint>

class CBlock;
class CBlockIndex;

// Access under cs_main. Each height in the 66-block window has a distinct
// slot. The full hash distinguishes blocks at the same height on forks.
class MinerPubkeyCache
{
    struct Entry {
        uint256 hash;
        int32_t height = -1;
        std::array<uint8_t, 33> key{};
    };

    std::array<Entry, 128> entries;
    const bool verify;
    size_t used = 0;
    uint64_t hits = 0, misses = 0, replacements = 0;
    uint64_t bypasses = 0, readErrors = 0, mismatches = 0;

public:
    explicit MinerPubkeyCache(bool verify) : verify(verify) {}

    // Return the original block load status, even for non-P2PK coinbases.
    bool Get(CBlockIndex* index, CBlock& scratch, uint8_t* pubkey);
    void Clear();
    void LogStats(int height) const;

    size_t Size() const { return used; }
    uint64_t Hits() const { return hits; }
    uint64_t Misses() const { return misses; }
    uint64_t Mismatches() const { return mismatches; }
};

#endif // KOMODO_MINERPUBKEYCACHE_H
