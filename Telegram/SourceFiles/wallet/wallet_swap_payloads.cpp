/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_swap_payloads.h"

#include <algorithm>

namespace Wallet::SwapPayloads {
namespace {

using Gram::CellKit::Builder;

constexpr auto kJettonTransfer = uint32_t(0x0F8A7EA5);
constexpr auto kStonV1Swap = uint32_t(0x25938561);
constexpr auto kStonV2Swap = uint32_t(0x6664DE2A);
constexpr auto kPtonV2TonTransfer = uint32_t(0x01F3835D);
constexpr auto kDeDustNativeSwap = uint32_t(0xEA06185D);
constexpr auto kDeDustJettonSwap = uint32_t(0xE3A0D482);
constexpr auto kStonDefaultReferralBps = uint64_t(10);

[[nodiscard]] CellPtr JettonTransfer(
		uint64_t queryId,
		const BigUint &amount,
		const Address &destination,
		const std::optional<Address> &response,
		uint64_t forwardTon,
		const CellPtr &forwardPayload) {
	return Builder()
		.storeUint(kJettonTransfer, 32)
		.storeUint(queryId, 64)
		.storeCoins(amount)
		.storeAddress(destination)
		.storeAddress(response)
		.storeBit(false) // no custom payload
		.storeCoins(forwardTon)
		.storeMaybeRef(forwardPayload)
		.endCell();
}

[[nodiscard]] CellPtr StonV1SwapBody(
		const Address &askJettonWallet,
		const BigUint &minAsk,
		const Address &user) {
	return Builder()
		.storeUint(kStonV1Swap, 32)
		.storeAddress(askJettonWallet)
		.storeCoins(minAsk)
		.storeAddress(user)
		.storeUint(0, 1) // no referral
		.endCell();
}

[[nodiscard]] CellPtr StonV2SwapBody(
		const Address &askJettonWallet,
		const BigUint &minAsk,
		const Address &user,
		uint32_t deadline) {
	const auto tail = Builder()
		.storeCoins(minAsk)
		.storeAddress(user)        // receiver
		.storeCoins(uint64_t(0))   // dex custom payload forward gas
		.storeMaybeRef(nullptr)    // dex custom payload
		.storeCoins(uint64_t(0))   // refund forward gas
		.storeMaybeRef(nullptr)    // refund payload
		.storeUint(kStonDefaultReferralBps, 16)
		.storeAddress(std::nullopt) // referral
		.endCell();
	return Builder()
		.storeUint(kStonV2Swap, 32)
		.storeAddress(askJettonWallet)
		.storeAddress(user) // refund
		.storeAddress(user) // excesses
		.storeUint(deadline, 64)
		.storeRef(tail)
		.endCell();
}

[[nodiscard]] CellPtr DeDustSwapParams(uint32_t deadline) {
	return Builder()
		.storeUint(deadline, 32)
		.storeAddress(std::nullopt) // recipient = sender
		.storeAddress(std::nullopt) // referral
		.storeMaybeRef(nullptr)     // fulfill payload
		.storeMaybeRef(nullptr)     // reject payload
		.endCell();
}

} // namespace

Message StonV1TonToJetton(const StonTonToJetton &args) {
	const auto payload = StonV1SwapBody(
		args.askJettonWallet,
		args.minAsk,
		args.user);
	return {
		.to = args.routerPtonWallet,
		.value = args.offer.add(BigUint(kStonV1TonToJettonForward)),
		.body = JettonTransfer(
			args.queryId,
			args.offer,
			args.router,
			std::nullopt,
			kStonV1TonToJettonForward,
			payload),
	};
}

Message StonV1JettonToAny(const StonJettonToAny &args) {
	const auto payload = StonV1SwapBody(
		args.askJettonWallet,
		args.minAsk,
		args.user);
	const auto gas = args.askNative
		? kStonV1JettonToTonGas
		: kStonV1JettonToJettonGas;
	const auto forward = args.askNative
		? kStonV1JettonToTonForward
		: kStonV1JettonToJettonForward;
	return {
		.to = args.userJettonWallet,
		.value = BigUint(gas),
		.body = JettonTransfer(
			args.queryId,
			args.offer,
			args.router,
			args.user,
			forward,
			payload),
	};
}

Message StonV2TonToJetton(const StonTonToJetton &args) {
	const auto payload = StonV2SwapBody(
		args.askJettonWallet,
		args.minAsk,
		args.user,
		args.deadline);
	const auto body = Builder()
		.storeUint(kPtonV2TonTransfer, 32)
		.storeUint(args.queryId, 64)
		.storeCoins(args.offer)
		.storeAddress(args.user) // refund
		.storeMaybeRef(payload)
		.endCell();
	return {
		.to = args.routerPtonWallet,
		.value = args.offer
			.add(BigUint(kStonV2TonToJettonForward))
			.add(BigUint(kStonV2PtonTransferGas)),
		.body = body,
	};
}

Message StonV2JettonToAny(const StonJettonToAny &args) {
	const auto payload = StonV2SwapBody(
		args.askJettonWallet,
		args.minAsk,
		args.user,
		args.deadline);
	return {
		.to = args.userJettonWallet,
		.value = BigUint(kStonV2JettonGas),
		.body = JettonTransfer(
			args.queryId,
			args.offer,
			args.router,
			args.user,
			kStonV2JettonForward,
			payload),
	};
}

Message DeDustNativeSwap(const DeDustNative &args) {
	const auto body = Builder()
		.storeUint(kDeDustNativeSwap, 32)
		.storeUint(args.queryId, 64)
		.storeCoins(args.amount)
		.storeAddress(args.pool)
		.storeUint(0, 1) // reserved
		.storeCoins(args.limit)
		.storeMaybeRef(nullptr) // next step
		.storeRef(DeDustSwapParams(args.deadline))
		.endCell();
	return {
		.to = args.nativeVault,
		.value = args.amount.add(BigUint(kDeDustNativeGas)),
		.body = body,
	};
}

Message DeDustJettonSwap(const DeDustJetton &args) {
	const auto payload = Builder()
		.storeUint(kDeDustJettonSwap, 32)
		.storeAddress(args.pool)
		.storeUint(0, 1) // reserved
		.storeCoins(args.limit)
		.storeMaybeRef(nullptr) // next step
		.storeRef(DeDustSwapParams(args.deadline))
		.endCell();
	return {
		.to = args.userJettonWallet,
		.value = BigUint(kDeDustJettonGas),
		.body = JettonTransfer(
			args.queryId,
			args.amount,
			args.jettonVault,
			args.user,
			kDeDustJettonForward,
			payload),
	};
}

CellPtr DeDustNativeAsset() {
	return Builder().storeUint(0, 4).endCell();
}

CellPtr DeDustJettonAsset(const Address &master) {
	return Builder()
		.storeUint(1, 4)
		.storeInt(master.workchain, 8)
		.storeBytes(master.hash.data(), 32)
		.endCell();
}

BigUint ApplySlippage(const BigUint &expected, int slippageBps) {
	const auto keep = uint32_t(std::clamp(10000 - slippageBps, 0, 10000));
	return expected.mulSmall(keep).divSmall(10000);
}

} // namespace Wallet::SwapPayloads
