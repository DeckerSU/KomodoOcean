#ifndef KOMODO_PREVOUTCACHE_H
#define KOMODO_PREVOUTCACHE_H

#include "primitives/transaction.h"
#include "memusage.h"
#include "util.h"

#include <list>
#include <map>
#include <vector>

// Only shared by block connection paths under cs_main. Retain all output
// positions, including empty scripts, so vout always indexes the original tx.
class PrevoutScriptCache
{
    struct Entry {
        std::vector<CScript> scripts;
        std::list<uint256>::iterator position;
        size_t bytes;
    };

    const size_t maxEntries;
    const size_t maxBytes;
    const bool verify;
    std::list<uint256> recent;
    std::map<uint256, Entry> entries;
    size_t bytes = 0;
    uint64_t hits = 0, misses = 0, evictions = 0, mismatches = 0;

    void Insert(const CTransaction& tx)
    {
        // Include both container nodes and the prevector allocations in
        // the memory estimate. Oversized transactions bypass the cache.
        size_t cost = memusage::MallocUsage(sizeof(memusage::stl_tree_node<decltype(entries)::value_type>))
                    + memusage::MallocUsage(sizeof(uint256) + 2 * sizeof(void*))
                    + memusage::MallocUsage(tx.vout.size() * sizeof(CScript));
        if (cost > maxBytes)
            return;

        std::vector<CScript> scripts;
        scripts.reserve(tx.vout.size());
        for (const auto& output : tx.vout) {
            scripts.push_back(output.scriptPubKey);
            cost += memusage::DynamicUsage(scripts.back());
            if (cost > maxBytes)
                return;
        }

        while (entries.size() >= maxEntries || bytes > maxBytes - cost) {
            auto oldest = entries.find(recent.back());
            bytes -= oldest->second.bytes;
            entries.erase(oldest);
            recent.pop_back();
            ++evictions;
        }
        recent.push_front(tx.GetHash());
        entries.emplace(tx.GetHash(), Entry{std::move(scripts), recent.begin(), cost});
        bytes += cost;
    }

public:
    PrevoutScriptCache(size_t count, size_t limit, bool check)
        : maxEntries(count), maxBytes(limit), verify(check) {}
    PrevoutScriptCache(const PrevoutScriptCache&) = delete;
    PrevoutScriptCache& operator=(const PrevoutScriptCache&) = delete;

    void Clear()
    {
        entries.clear();
        recent.clear();
        bytes = 0;
    }

    size_t Size() const { return entries.size(); }
    size_t Usage() const { return bytes; }
    uint64_t Mismatches() const { return mismatches; }

    void LogStats(int height) const
    {
        LogPrintf("PrevoutCache height=%d hits=%u misses=%u evictions=%u entries=%u bytes=%u mismatches=%u\n",
                  height, hits, misses, evictions, Size(), Usage(), Mismatches());
    }

    // The caller supplies its original lookup. A null block hash denotes a
    // mempool result. Neither those results nor failed lookups are cached.
    template <typename Lookup>
    bool GetScript(const COutPoint& out, CScript& script, Lookup lookup)
    {
        auto it = entries.find(out.hash);
        const bool hit = it != entries.end();
        if (hit) {
            ++hits;
            recent.splice(recent.begin(), recent, it->second.position);
            if (!verify) {
                if (out.n >= it->second.scripts.size())
                    return false;
                script = it->second.scripts[out.n];
                return true;
            }
        } else {
            ++misses;
        }

        CTransaction tx;
        uint256 blockHash;
        const bool found = lookup(out.hash, tx, blockHash) && out.n < tx.vout.size();
        if (hit) {
            // In verification mode the original lookup is authoritative.
            const auto& scripts = it->second.scripts;
            if (found != (out.n < scripts.size()) || (found && scripts[out.n] != tx.vout[out.n].scriptPubKey)) {
                ++mismatches;
                LogPrintf("PrevoutCache mismatch for %s:%u, clearing cache\n", out.hash.GetHex(), out.n);
                Clear();
            }
        } else if (found && maxEntries && !blockHash.IsNull() && tx.GetHash() == out.hash) {
            Insert(tx);
        }
        if (found)
            script = tx.vout[out.n].scriptPubKey;
        return found;
    }
};

#endif // KOMODO_PREVOUTCACHE_H
