/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// Gram fork: the swap screen of the wallet. Wallet::Tokens::OpenSwap()
// (wallet_tokens_api.h) is implemented here as well.

namespace Main {
class SessionShow;
} // namespace Main

namespace Wallet {

// `pay` / `get`: jetton masters or Tokens::kGramMaster.
void ShowSwapBox(
	std::shared_ptr<Main::SessionShow> show,
	const QString &pay,
	const QString &get);

} // namespace Wallet
