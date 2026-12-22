#include <gtest/gtest.h>
#include <functional>

#include "crosschain.h"
#include "prevoutcache.h"

namespace {

CTransaction Parent(int value)
{
    CMutableTransaction tx;
    tx.vout.emplace_back(value, CScript());
    tx.vout.emplace_back(value + 1, CScript() << OP_1);
    tx.vout.emplace_back(value + 2, CScript() << std::vector<unsigned char>(80, 42));
    return CTransaction(tx);
}

struct Lookup {
    std::map<uint256, CTransaction> transactions;
    unsigned calls = 0;
    bool confirmed = true;

    bool operator()(const uint256& hash, CTransaction& parent, uint256& block)
    {
        ++calls;
        auto it = transactions.find(hash);
        if (it == transactions.end())
            return false;
        parent = it->second;
        if (confirmed)
            block = uint256S("01");
        return true;
    }

    uint256 Add(int value)
    {
        const auto tx = Parent(value);
        transactions.emplace(tx.GetHash(), tx);
        return tx.GetHash();
    }
};

TEST(PrevoutScriptCache, PreservesPositionsAndFullScripts)
{
    Lookup db;
    const auto id = db.Add(1);
    PrevoutScriptCache cache(2, 4096, false);
    CScript script;
    for (unsigned n : {1u, 0u, 2u}) {
        ASSERT_TRUE(cache.GetScript(COutPoint(id, n), script, std::ref(db)));
        EXPECT_EQ(db.transactions.at(id).vout[n].scriptPubKey, script);
    }
    EXPECT_FALSE(cache.GetScript(COutPoint(id, 3), script, std::ref(db)));
    EXPECT_EQ(1u, db.calls);
    cache.Clear();
    EXPECT_EQ(0u, cache.Size());
    EXPECT_EQ(0u, cache.Usage());
    EXPECT_TRUE(cache.GetScript(COutPoint(id, 1), script, std::ref(db)));
    EXPECT_EQ(2u, db.calls);
}

TEST(PrevoutScriptCache, EvictsLeastRecentlyUsed)
{
    Lookup db;
    const auto a = db.Add(1), b = db.Add(2), c = db.Add(3);
    PrevoutScriptCache cache(2, 4096, false);
    CScript script;
    for (const auto& id : {a, b, a, c, a})
        ASSERT_TRUE(cache.GetScript(COutPoint(id, 0), script, std::ref(db)));
    EXPECT_EQ(3u, db.calls);
    EXPECT_EQ(2u, cache.Size());
    EXPECT_TRUE(cache.GetScript(COutPoint(b, 1), script, std::ref(db)));
    EXPECT_EQ(4u, db.calls);
}

TEST(PrevoutScriptCache, EnforcesMemoryBudgetAndDisabledMode)
{
    Lookup db;
    const auto a = db.Add(1), b = db.Add(2);
    CScript script;
    PrevoutScriptCache probe(1, 4096, false);
    ASSERT_TRUE(probe.GetScript(COutPoint(a, 0), script, std::ref(db)));
    const size_t one = probe.Usage();
    ASSERT_GT(one, 0u);
    PrevoutScriptCache cache(10, one, false);
    for (const auto& id : {a, b, a})
        ASSERT_TRUE(cache.GetScript(COutPoint(id, 1), script, std::ref(db)));
    EXPECT_EQ(4u, db.calls);
    EXPECT_EQ(one, cache.Usage());
    PrevoutScriptCache small(10, one - 1, false), disabled(0, one, false);
    for (auto* bypass : {&small, &disabled}) {
        EXPECT_TRUE(bypass->GetScript(COutPoint(a, 2), script, std::ref(db)));
        EXPECT_EQ(0u, bypass->Size());
        EXPECT_EQ(db.transactions.at(a).vout[2].scriptPubKey, script);
    }
}

TEST(PrevoutScriptCache, DoesNotRetainMissingMempoolOrMismatchedTransactions)
{
    Lookup db;
    const auto id = db.Add(1);
    const COutPoint out(id, 1);
    PrevoutScriptCache cache(2, 4096, false);
    CScript script;
    EXPECT_FALSE(cache.GetScript(COutPoint(id, 3), script, std::ref(db)));
    db.confirmed = false;
    EXPECT_TRUE(cache.GetScript(out, script, std::ref(db)));
    db.confirmed = true;
    db.transactions[id] = Parent(2);
    EXPECT_TRUE(cache.GetScript(out, script, std::ref(db)));
    db.transactions.clear();
    EXPECT_FALSE(cache.GetScript(out, script, std::ref(db)));
    EXPECT_EQ(0u, cache.Size());
    EXPECT_EQ(4u, db.calls);
}

TEST(PrevoutScriptCache, VerificationUsesOriginalResult)
{
    Lookup db;
    const auto id = db.Add(1);
    const COutPoint out(id, 1);
    PrevoutScriptCache cache(2, 4096, true);
    CScript script;
    ASSERT_TRUE(cache.GetScript(out, script, std::ref(db)));
    ASSERT_TRUE(cache.GetScript(out, script, std::ref(db)));
    EXPECT_EQ(2u, db.calls);
    EXPECT_EQ(0u, cache.Mismatches());
    CMutableTransaction changed(db.transactions.at(id));
    changed.vout[1].scriptPubKey = CScript() << OP_2;
    db.transactions[id] = CTransaction(changed);
    ASSERT_TRUE(cache.GetScript(out, script, std::ref(db)));
    EXPECT_EQ(changed.vout[1].scriptPubKey, script);
    EXPECT_EQ(1u, cache.Mismatches());
    EXPECT_EQ(0u, cache.Size());

    db.transactions[id] = Parent(1);
    ASSERT_TRUE(cache.GetScript(out, script, std::ref(db)));
    db.transactions.clear();
    EXPECT_FALSE(cache.GetScript(out, script, std::ref(db)));
    EXPECT_EQ(2u, cache.Mismatches());
    EXPECT_EQ(0u, cache.Size());
}

TEST(PrevoutScriptCache, AuthorityReusesScriptsButChecksEveryInput)
{
    struct MockEval : Eval {
        mutable Lookup db;
        Eval* previous = EVAL_TEST;
        MockEval() { EVAL_TEST = this; }
        ~MockEval() { EVAL_TEST = previous; }
        bool GetTxUnconfirmed(const uint256& hash, CTransaction& parent, uint256& block) const override
        {
            return db(hash, parent, block);
        }
    } eval;
    CrosschainAuthority auth = {};
    auth.size = auth.requiredSigs = 2;
    CMutableTransaction parent;
    for (unsigned i = 0; i < 2; ++i) {
        std::vector<unsigned char> key(33, i + 2);
        std::copy(key.begin(), key.end(), auth.notaries[i]);
        parent.vout.emplace_back(1, CScript() << key << OP_CHECKSIG);
    }
    const auto id = parent.GetHash();
    eval.db.transactions.emplace(id, CTransaction(parent));
    CMutableTransaction spend;
    spend.vin.emplace_back(COutPoint(id, 0));
    spend.vin.emplace_back(COutPoint(id, 1));
    PrevoutScriptCache cache(2, 4096, false);
    EXPECT_TRUE(CrossChain::CheckTxAuthority(CTransaction(spend), auth, &cache));
    EXPECT_EQ(1u, eval.db.calls);
    spend.vin[1].prevout.n = 0;
    EXPECT_FALSE(CrossChain::CheckTxAuthority(CTransaction(spend), auth, &cache));
    spend.vin[1].prevout.n = parent.vout.size();
    EXPECT_FALSE(CrossChain::CheckTxAuthority(CTransaction(spend), auth, &cache));
    EXPECT_EQ(1u, eval.db.calls);
    EXPECT_FALSE(CrossChain::CheckTxAuthority(CTransaction(spend), auth));
}

} // namespace
