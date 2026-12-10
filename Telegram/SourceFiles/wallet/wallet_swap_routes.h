/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// Gram fork: swap quotes and messages.
//
// STON.fi: the pool, the router and its wallets come from the DEX's own
// simulate endpoint (STON.fi spreads pools over dozens of routers, so there
// is no single on-chain place to ask); only constant-product routers v1,
// v2.1 and v2.2 are accepted. DeDust: classic vaults and volatile pools,
// found and priced on-chain through get-methods (toncenter proxy of the
// client). Message layouts live in wallet_swap_payloads.*.

#include "base/flat_map.h"
#include "base/weak_ptr.h"
#include "wallet/wallet_swap_payloads.h"

#include <QtCore/QJsonArray>

class QNetworkAccessManager;

namespace Main {
class Session;
} // namespace Main

namespace Wallet {
class Api;
} // namespace Wallet

namespace Wallet::Swap {

using Gram::CellKit::BigUint;

enum class Venue : uchar {
	StonV1,
	StonV2,
	DeDust,
};

[[nodiscard]] QString VenueName(Venue venue);

struct Quote {
	Venue venue = Venue::StonV2;
	BigUint offer;
	BigUint ask;
	double priceImpact = 0.;

	// STON.fi
	QString router;
	QString ptonWallet;      // router's proxy-TON wallet
	QString askRouterWallet; // router's wallet of the ask asset

	// DeDust
	QString pool;
};

struct BuiltSwap {
	std::vector<SwapPayloads::Message> messages;
	BigUint minAsk;
	BigUint attachedNano; // GRAM leaving beyond the offered amount
};

class Router final : public base::has_weak_ptr {
public:
	explicit Router(not_null<Main::Session*> session);
	~Router();

	// `pay` / `get` are jetton masters or Tokens::kGramMaster. A new call
	// drops the answer of the previous one. Quotes come best first.
	void quote(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		int slippageBps,
		Fn<void(std::vector<Quote>)> done);

	void build(
		const QString &pay,
		const QString &get,
		const Quote &quote,
		int slippageBps,
		Fn<void(BuiltSwap)> done,
		Fn<void(QString)> fail);

private:
	using Stack = QJsonArray;

	void runGet(
		const QString &address,
		const QString &method,
		QJsonArray stack,
		Fn<void(Stack)> done,
		Fn<void()> fail);
	void quoteSton(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		int slippageBps,
		Fn<void(std::optional<Quote>)> done);
	void quoteDeDust(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		Fn<void(std::optional<Quote>)> done);
	void userJettonWallet(
		const QString &master,
		Fn<void(QString)> done,
		Fn<void()> fail);

	const not_null<Main::Session*> _session;
	const std::unique_ptr<Wallet::Api> _api;
	const std::unique_ptr<QNetworkAccessManager> _network;
	base::flat_map<QString, QString> _dedustPools; // master -> pool
	base::flat_map<QString, QString> _userWallets; // master -> wallet
	uint64 _generation = 0;

};

} // namespace Wallet::Swap
