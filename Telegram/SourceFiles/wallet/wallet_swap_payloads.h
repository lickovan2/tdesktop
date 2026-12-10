/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// Gram fork: swap messages for STON.fi (router v1, v2.1 / v2.2 constant
// product) and DeDust (classic vaults). Plain C++ on top of gram_cell, so
// every layout is checked cell-hash for cell-hash against @ston-fi/sdk 2.7
// and @dedust/sdk 0.8.7 outside the client build.

#include "gram/gram_cell.h"

namespace Wallet::SwapPayloads {

using Gram::CellKit::Address;
using Gram::CellKit::BigUint;
using Gram::CellKit::CellPtr;

struct Message {
	Address to;
	BigUint value;
	CellPtr body;
};

// Gas the SDKs attach by default, nanograms.
inline constexpr auto kStonV1TonToJettonForward = uint64_t(185'000'000);
inline constexpr auto kStonV1JettonToTonGas = uint64_t(170'000'000);
inline constexpr auto kStonV1JettonToTonForward = uint64_t(125'000'000);
inline constexpr auto kStonV1JettonToJettonGas = uint64_t(220'000'000);
inline constexpr auto kStonV1JettonToJettonForward = uint64_t(175'000'000);
inline constexpr auto kStonV2TonToJettonForward = uint64_t(300'000'000);
inline constexpr auto kStonV2PtonTransferGas = uint64_t(10'000'000);
inline constexpr auto kStonV2JettonGas = uint64_t(300'000'000);
inline constexpr auto kStonV2JettonForward = uint64_t(240'000'000);
inline constexpr auto kDeDustNativeGas = uint64_t(200'000'000);
inline constexpr auto kDeDustJettonGas = uint64_t(300'000'000);
inline constexpr auto kDeDustJettonForward = uint64_t(250'000'000);

struct StonTonToJetton {
	Address routerPtonWallet; // the router's proxy-TON wallet (message target)
	Address router;
	Address askJettonWallet;  // the router's wallet of the asked jetton
	BigUint offer;
	BigUint minAsk;
	Address user;
	uint32_t deadline = 0;    // v2 only
	uint64_t queryId = 0;
};

struct StonJettonToAny {
	Address userJettonWallet; // the user's wallet of the offered jetton
	Address router;
	Address askJettonWallet;  // router's wallet of the ask (pTON for GRAM)
	BigUint offer;
	BigUint minAsk;
	Address user;
	bool askNative = false;   // picks the SDK gas pair
	uint32_t deadline = 0;    // v2 only
	uint64_t queryId = 0;
};

[[nodiscard]] Message StonV1TonToJetton(const StonTonToJetton &args);
[[nodiscard]] Message StonV1JettonToAny(const StonJettonToAny &args);
[[nodiscard]] Message StonV2TonToJetton(const StonTonToJetton &args);
[[nodiscard]] Message StonV2JettonToAny(const StonJettonToAny &args);

struct DeDustNative {
	Address nativeVault;
	Address pool;
	BigUint amount;
	BigUint limit;
	uint32_t deadline = 0;
	uint64_t queryId = 0;
};

struct DeDustJetton {
	Address userJettonWallet;
	Address jettonVault;
	Address pool;
	BigUint amount;
	BigUint limit;
	Address user;
	uint32_t deadline = 0;
	uint64_t queryId = 0;
};

[[nodiscard]] Message DeDustNativeSwap(const DeDustNative &args);
[[nodiscard]] Message DeDustJettonSwap(const DeDustJetton &args);

// DeDust asset slices: native = 0b0000, jetton = 0b0001 + wc + hash.
[[nodiscard]] CellPtr DeDustNativeAsset();
[[nodiscard]] CellPtr DeDustJettonAsset(const Address &master);

// minimum = expected * (10000 - slippageBps) / 10000
[[nodiscard]] BigUint ApplySlippage(const BigUint &expected, int slippageBps);

} // namespace Wallet::SwapPayloads
