#include <algorithm>
#include <gtest/gtest.h>

#include "komodo_bitcoind.h"
#include "main.h"
#include "minerpubkeycache.h"
#include "streams.h"

namespace {

// Exercise the real disk loader and coinbase script extraction in isolation.
class MinerPubkeyCacheTest : public testing::Test
{
    boost::filesystem::path dir;
    const bool hadDatadir = mapArgs.count("-datadir") != 0;
    const std::string oldDatadir = GetArg("-datadir", "");

protected:
    MinerPubkeyCache cache{false};
    CBlockIndex index;
    uint256 hash;
    CBlock scratch;
    std::array<uint8_t, 33> result{};

    void SetUp() override
    {
        namespace fs = boost::filesystem;
        const auto temp = fs::temp_directory_path() / fs::unique_path();
        ASSERT_TRUE(fs::create_directory(temp));
        dir = temp;
        mapArgs["-datadir"] = dir.string();
        ClearDatadirCache();
        index.nHeight = 845000;
        index.nStatus = BLOCK_HAVE_DATA;
        index.nFile = 0;
        index.nDataPos = 0;
        index.phashBlock = &hash;
    }

    void TearDown() override
    {
        if (dir.empty())
            return;
        if (hadDatadir)
            mapArgs["-datadir"] = oldDatadir;
        else
            mapArgs.erase("-datadir");
        ClearDatadirCache();
        boost::filesystem::remove_all(dir);
    }

    void WriteCoinbase(const CScript& script, bool updateHeader = true)
    {
        CMutableTransaction tx;
        tx.vin.resize(1);
        tx.vout.emplace_back(1, script);
        CBlock block;
        block.vtx.emplace_back(tx);
        if (updateHeader)
            block.nTime = ++index.nTime;
        else
            block.nTime = index.nTime;
        hash = block.GetHash();
        CAutoFile file(OpenBlockFile(index.GetBlockPos(), false), SER_DISK, CLIENT_VERSION);
        ASSERT_FALSE(file.IsNull());
        file << block;
    }

    CScript Key(uint8_t prefix)
    {
        return CScript() << std::vector<uint8_t>(prefix == 4 ? 65 : 33, prefix) << OP_CHECKSIG;
    }
};

TEST_F(MinerPubkeyCacheTest, WindowAndOverwrite)
{
    LOCK(cs_main);
    WriteCoinbase(Key(2));
    for (int pass = 0; pass < 2; ++pass) {
        for (int h = 845000; h < 845066; ++h) {
            index.nHeight = h;
            result.fill(0);
            ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
            EXPECT_EQ(2, result[0]);
        }
    }
    EXPECT_EQ(66u, cache.Size());
    EXPECT_EQ(66u, cache.Misses());
    EXPECT_EQ(66u, cache.Hits());
    index.nHeight = 845000 + 128;
    ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
    EXPECT_EQ(66u, cache.Size());
    index.nHeight = 845000;
    ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
    EXPECT_EQ(68u, cache.Misses());
    cache.Clear();
    EXPECT_EQ(0u, cache.Size());
    ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
    EXPECT_EQ(69u, cache.Misses());
}

TEST_F(MinerPubkeyCacheTest, SameHeightForkAndMissingBlock)
{
    LOCK(cs_main);
    WriteCoinbase(Key(2));
    const uint256 first = hash;
    ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
    WriteCoinbase(Key(3));
    ASSERT_NE(first, hash);
    ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
    EXPECT_EQ(3, result[0]);
    EXPECT_EQ(2u, cache.Misses());
    index.nStatus = 0;
    EXPECT_FALSE(cache.Get(&index, scratch, result.data()));
    cache.Clear();
    EXPECT_FALSE(cache.Get(&index, scratch, result.data()));
    EXPECT_EQ(0u, cache.Size());
}

TEST_F(MinerPubkeyCacheTest, EligibilityUsesActiveAncestorsAndMatchesUncachedPath)
{
    LOCK(cs_main);
    WriteCoinbase(Key(2));
    CChain saved;
    std::swap(saved, chainActive);
    chainActive.SetTip(&index);
    struct Window {
        uint8_t keys[66][33]{};
        int32_t mids[66]{};
        uint32_t times[66]{};
        int32_t count = 0;
        int32_t flag;
        Window(int height, MinerPubkeyCache* keysCache)
        {
            flag = komodo_eligiblenotary(keys, mids, times, &count, height, keysCache);
        }
    };
    const int height = index.nHeight + 1;
    const Window original(height, nullptr);
    const Window cold(height, &cache);
    const Window warm(height, &cache);
    std::swap(saved, chainActive);
    EXPECT_EQ(1u, cache.Misses());
    EXPECT_EQ(1u, cache.Hits());
    EXPECT_EQ(0, warm.keys[0][0]);
    EXPECT_EQ(2, warm.keys[1][0]);
    for (auto window : {&cold, &warm}) {
        EXPECT_EQ(original.flag, window->flag);
        EXPECT_EQ(original.count, window->count);
        EXPECT_EQ(0, memcmp(original.keys, window->keys, sizeof(original.keys)));
        EXPECT_EQ(0, memcmp(original.mids, window->mids, sizeof(original.mids)));
        EXPECT_EQ(0, memcmp(original.times, window->times, sizeof(original.times)));
    }
}

TEST_F(MinerPubkeyCacheTest, PreservesNonP2PKAndUncompressedResults)
{
    LOCK(cs_main);
    WriteCoinbase(CScript() << OP_1);
    result.fill(42);
    ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
    EXPECT_EQ(0u, cache.Size());
    EXPECT_TRUE(std::all_of(result.begin(), result.end(), [](uint8_t b) { return b == 0; }));

    WriteCoinbase(Key(4));
    ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
    result.fill(0);
    ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
    EXPECT_EQ(1u, cache.Hits());
    EXPECT_TRUE(std::all_of(result.begin(), result.end(), [](uint8_t b) { return b == 4; }));
}

TEST_F(MinerPubkeyCacheTest, WrongHeaderBypassesCache)
{
    LOCK(cs_main);
    WriteCoinbase(Key(2));
    hash.SetNull();
    ASSERT_TRUE(cache.Get(&index, scratch, result.data()));
    EXPECT_EQ(2, result[0]);
    EXPECT_EQ(0u, cache.Size());
    EXPECT_EQ(1u, cache.Mismatches());
}

TEST_F(MinerPubkeyCacheTest, VerificationUsesDiskResultAndClearsAllEntries)
{
    LOCK(cs_main);
    MinerPubkeyCache checked(true);
    WriteCoinbase(Key(2));
    ASSERT_TRUE(checked.Get(&index, scratch, result.data()));
    ++index.nHeight;
    ASSERT_TRUE(checked.Get(&index, scratch, result.data()));
    ASSERT_TRUE(checked.Get(&index, scratch, result.data()));
    EXPECT_EQ(2u, checked.Size());
    EXPECT_EQ(0u, checked.Mismatches());
    // Simulate a changed body under the same header.
    WriteCoinbase(Key(3), false);
    ASSERT_TRUE(checked.Get(&index, scratch, result.data()));
    EXPECT_EQ(3, result[0]);
    EXPECT_EQ(1u, checked.Mismatches());
    EXPECT_EQ(0u, checked.Size());
    ASSERT_TRUE(checked.Get(&index, scratch, result.data()));
    index.nFile = 1;
    EXPECT_FALSE(checked.Get(&index, scratch, result.data()));
    EXPECT_EQ(2u, checked.Mismatches());
    EXPECT_EQ(0u, checked.Size());
}

} // namespace
