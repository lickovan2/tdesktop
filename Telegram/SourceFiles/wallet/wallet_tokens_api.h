/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// Gram fork: shared contract between the jettons tab / market data
// (wallet_market.*), the swap flow (wallet_swap*.*) and the in-chat
// CA / cashtag token card (history token card). Each side implements only
// its own functions; nobody edits this header without updating all users.

#include "base/basic_types.h"

#include <QtCore/QString>
#include <QtGui/QImage>

#include <vector>

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Wallet::Tokens {

// The native coin is addressed by this pseudo master everywhere.
inline constexpr auto kGramMaster = "native";

struct TokenMeta {
	QString master;   // jetton master, user-friendly bounceable (EQ...)
	QString symbol;
	QString name;
	int decimals = 9;
	QString imageUrl;
};

struct TokenMarket {
	double priceUsd = 0.;
	double priceGram = 0.;
	double change24hPct = 0.; // +12.4 means +12.4%
	double mcapUsd = 0.;
	int holders = 0;
	bool valid = false;
};

struct TokenBalance {
	TokenMeta meta;
	TokenMarket market;
	QString walletAddress; // owner's jetton wallet
	QString balanceUnits;  // raw integer units as decimal string
};

enum class ChartRange {
	Day,
	Week,
	Month,
};

struct ChartPoint {
	int64 time = 0;   // unix seconds
	double usd = 0.;
};

// ---- wallet_market.cpp (jettons / market agent) ----

// Metadata + market snapshot of one token. `done` on the main thread,
// cached for a short time; `fail` when the address is not a jetton.
void RequestToken(
	not_null<Main::Session*> session,
	const QString &master,
	Fn<void(TokenMeta, TokenMarket)> done,
	Fn<void()> fail = nullptr);

void RequestChart(
	not_null<Main::Session*> session,
	const QString &master,
	ChartRange range,
	Fn<void(std::vector<ChartPoint>)> done);

// Round token picture (native coin -> official GRAM logo), size in px.
void RequestTokenImage(
	not_null<Main::Session*> session,
	const QString &master,
	int size,
	Fn<void(QImage)> done);

// Balances of the signed-in wallet, non-zero jettons only.
void RequestBalances(
	not_null<Main::Session*> session,
	Fn<void(std::vector<TokenBalance>)> done);

// Normalizes any raw / user-friendly address text to the EQ... form,
// empty if it is not an address.
[[nodiscard]] QString NormalizeAddress(const QString &text);

// ---- wallet_swap.cpp (swap agent) ----

// Opens the wallet on the swap screen with the pair preset.
// Use kGramMaster for the native coin.
void OpenSwap(
	not_null<Window::SessionController*> controller,
	const QString &payMaster,
	const QString &getMaster);

} // namespace Wallet::Tokens
