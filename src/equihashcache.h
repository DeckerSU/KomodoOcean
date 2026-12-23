#ifndef KOMODO_EQUIHASHCACHE_H
#define KOMODO_EQUIHASHCACHE_H

#include "crypto/equihash.h"
#include "hash.h"
#include "primitives/block.h"
#include "streams.h"
#include "util.h"
#include "version.h"

#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <mutex>

// Standard KMD (200, 9) headers include the nonce, three CompactSize
// bytes and the complete 1344-byte solution. Compare all bytes on a hit.
class EquihashCache
{
    static constexpr size_t solutionSize = equihash_solution_size(200, 9);
    static constexpr size_t headerSize = CBlockHeader::HEADER_SIZE + 3 + solutionSize;
    using Header = std::array<CSerializeData::value_type, headerSize>;

    const size_t capacity;
    const bool verify;
    mutable std::mutex mutex;
    bool active = false;
    bool disabled = false;
    uint64_t generation = 0;
    std::map<uint256, Header> entries;
    std::deque<uint256> fifo;

    void Clear()
    {
        active = false;
        ++generation;
        entries.clear();
        fifo.clear();
    }

public:
    EquihashCache(size_t capacity, bool verify) : capacity(capacity), verify(verify) {}

    bool IsActive() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return active;
    }

    void SetActive(bool enable)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (enable && capacity && !disabled)
            active = true;
        else if (active)
            Clear();
    }

    template <typename Validator>
    bool Check(const CBlockHeader& block, Validator validate)
    {
        std::unique_lock<std::mutex> lock(mutex);
        if (!active || block.nSolution.size() != solutionSize) {
            lock.unlock();
            return validate();
        }
        const uint64_t current = generation;
        lock.unlock();

        CDataStream bytes(SER_GETHASH, PROTOCOL_VERSION);
        bytes.reserve(headerSize);
        bytes << block;
        if (bytes.size() != headerSize)
            return validate();
        const uint256 hash = Hash(bytes.begin(), bytes.end());

        lock.lock();
        const auto it = entries.find(hash);
        const bool hit = current == generation && it != entries.end() &&
                         std::equal(bytes.begin(), bytes.end(), it->second.begin());
        lock.unlock();
        if (hit && !verify)
            return true;

        // Never hold the cache lock while validating. A concurrent reset
        // must not allow an in-flight check to repopulate the new cache.
        const bool valid = validate();
        lock.lock();
        if (hit && !valid) {
            Clear();
            disabled = true;
            lock.unlock();
            LogPrintf("Equihash cache verification failed for %s, disabling cache until restart\n", hash.GetHex());
        } else if (valid && !hit && current == generation && !entries.count(hash)) {
            if (entries.size() == capacity) {
                entries.erase(fifo.front());
                fifo.pop_front();
            }
            auto& header = entries[hash];
            std::copy(bytes.begin(), bytes.end(), header.begin());
            fifo.push_back(hash);
        }
        return valid;
    }
};

#endif // KOMODO_EQUIHASHCACHE_H
