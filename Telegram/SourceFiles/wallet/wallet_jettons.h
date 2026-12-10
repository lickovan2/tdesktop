/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// Gram fork: the "Tokens" tab of the wallet panel and the token box.

#include "wallet/wallet_tokens_api.h"

namespace Main {
class Session;
class SessionShow;
} // namespace Main

namespace Ui {
class RpWidget;
class VerticalLayout;
} // namespace Ui

namespace Wallet {

// Which list the panel shows besides transactions / collectibles.
[[nodiscard]] bool TokensTab(not_null<Main::Session*> session);
[[nodiscard]] rpl::producer<bool> TokensTabValue(
	not_null<Main::Session*> session);
void SetTokensTab(not_null<Main::Session*> session, bool tokens);

// Adds the tokens list to the wallet column. It shows itself only while
// the tokens tab is active and reloads balances every time it opens.
not_null<Ui::RpWidget*> AddTokensList(
	not_null<Ui::VerticalLayout*> column,
	std::shared_ptr<Main::SessionShow> show);

// Balance, chart, market cap and Buy / Send / Sell for one token.
void ShowTokenBox(
	std::shared_ptr<Main::SessionShow> show,
	Tokens::TokenBalance balance);

} // namespace Wallet
