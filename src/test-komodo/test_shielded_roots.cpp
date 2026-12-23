#include <gtest/gtest.h>

#include "chainparams.h"
#include "coins.h"
#include "consensus/validation.h"
#include "komodo_globals.h"
#include "main.h"

namespace {

// Keep only the two historical anchors in this view. A request for either
// tree identifies the original path without needing a copy of chainstate.
struct TreeRequested {};

class AnchorView : public CCoinsView
{
public:
    uint256 sprout = uint256S("4e43e43d3569c1155cc9340f46b58425e3d86890076739f19298bc66e6a7acf2");
    uint256 sapling = uint256S("1ccce5445c492209c1d6e3e0bf21711e6f4012fddb724073dca473eb34a7d8a2");

    uint256 GetBestAnchor(ShieldedType type) const override
    {
        return type == SPROUT ? sprout : sapling;
    }

    bool GetSproutAnchorAt(const uint256&, SproutMerkleTree&) const override { throw TreeRequested{}; }
    bool GetSaplingAnchorAt(const uint256&, SaplingMerkleTree&) const override { throw TreeRequested{}; }
};

class ShieldedRootsTest : public testing::Test
{
    const int oldActivation = Params(CBaseChainParams::MAIN).GetConsensus()
        .vUpgrades[Consensus::UPGRADE_SAPLING].nActivationHeight;
    const int oldSapling = ASSETCHAINS_SAPLING;
    const assetchain oldChain = chainName;
    uint256 parentHash = uint256S("01");

protected:
    AnchorView base;
    CBlockIndex parent, index;
    CBlock block;

    void SetUp() override
    {
        SelectParams(CBaseChainParams::MAIN);
        chainName = assetchain();
        komodo_setactivation(1140409);
        parent.nHeight = 1229025;
        parent.nTime = 1550188839;
        parent.phashBlock = &parentHash;
        index.pprev = &parent;
        index.nHeight = parent.nHeight + 1;
        block.nTime = index.nTime = 1550188916;
        block.hashPrevBlock = parentHash;
        block.hashFinalSaplingRoot = base.sapling;
        auto tx = CreateNewContextualCMutableTransaction(Params().GetConsensus(), index.nHeight);
        tx.vin.resize(1);
        tx.vin[0].scriptSig = CScript() << index.nHeight << OP_0;
        tx.vout.emplace_back(1, CScript() << OP_TRUE);
        block.vtx.emplace_back(tx);
    }

    void TearDown() override
    {
        SelectParams(CBaseChainParams::MAIN);
        komodo_setactivation(oldActivation);
        ASSETCHAINS_SAPLING = oldSapling;
        chainName = oldChain;
        SelectParams(CBaseChainParams::REGTEST);
    }

    bool Check(CValidationState& state)
    {
        LOCK(cs_main);
        CCoinsViewCache view(&base);
        view.SetBestBlock(parentHash);
        return ConnectBlock(block, state, &index, view, true, false);
    }
};

TEST_F(ShieldedRootsTest, ReusesAnchorsAndChecksHeader)
{
    CValidationState valid;
    ASSERT_TRUE(Check(valid)) << valid.GetRejectReason();
    block.hashFinalSaplingRoot.SetNull();
    CValidationState invalid;
    EXPECT_FALSE(Check(invalid));
    EXPECT_EQ("bad-sapling-root-in-block", invalid.GetRejectReason());
}

TEST_F(ShieldedRootsTest, RequiresHeightAndParentTime)
{
    CValidationState state;
    parent.nTime = KOMODO_SAPLING_DEADLINE - 1;
    EXPECT_THROW(Check(state), TreeRequested);
    parent.nTime = KOMODO_SAPLING_DEADLINE;
    EXPECT_TRUE(Check(state)) << state.GetRejectReason();
    --index.nHeight;
    --parent.nHeight;
    EXPECT_THROW(Check(state), TreeRequested);
}

TEST_F(ShieldedRootsTest, StillRejectsShieldedTransactions)
{
    CMutableTransaction tx(block.vtx.front());
    const auto reject = [&](const char* reason) {
        block.vtx.front() = CTransaction(tx);
        CValidationState state;
        EXPECT_FALSE(Check(state));
        EXPECT_EQ(reason, state.GetRejectReason());
    };
    tx.vjoinsplit.resize(1);
    tx.vjoinsplit.front().proof = libzcash::GrothProof();
    reject("bad-txns-acpublic-chain");
    tx.vjoinsplit.clear();
    tx.vShieldedSpend.resize(1);
    reject("bad-txns-acpublic-chain");
    tx.vShieldedSpend.clear();
    tx.vShieldedOutput.resize(1);
    reject("bad-txns-acpublic-chain");
    tx.vShieldedOutput.clear();
    tx.valueBalance = 1;
    reject("bad-txns-valuebalance-nonzero");
}

TEST_F(ShieldedRootsTest, RequiresBothHistoricalAnchors)
{
    CValidationState state;
    const auto sprout = base.sprout;
    base.sprout.SetNull();
    EXPECT_THROW(Check(state), TreeRequested);
    base.sprout = sprout;
    base.sapling.SetNull();
    EXPECT_THROW(Check(state), TreeRequested);
}

TEST_F(ShieldedRootsTest, OnlyKMDMainnet)
{
    CValidationState state;
    chainName = assetchain("ZEX");
    EXPECT_THROW(Check(state), TreeRequested);
    chainName = assetchain();
    SelectParams(CBaseChainParams::REGTEST);
    EXPECT_THROW(Check(state), TreeRequested);
}

} // namespace
