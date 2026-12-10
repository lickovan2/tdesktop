/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_swap_routes.h"

#include "base/unixtime.h"
#include "main/main_session.h"
#include "wallet/wallet_api.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_tokens_api.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QUrlQuery>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>

namespace Wallet::Swap {
namespace {

using namespace Gram::CellKit;
using namespace SwapPayloads;

constexpr auto kStonApi = "https://api.ston.fi/v1/swap/simulate";
constexpr auto kStonNative = "EQAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAM9c";
// The one router the v1 SDK class accepts.
constexpr auto kStonV1Router = "EQB3ncyBUTjZUA5EnFKR5_EnOMI9V1tTEAAPaiU71gc4TiUt";
constexpr auto kDeDustFactory = "EQBfBWT7X2BHg9tXAxzhz2aKiNTU1tpt5NsiK0uSDW_YAJ67";
constexpr auto kDeDustNativeVault
	= "EQDa4VOnTYlLvDJ0gZjNYm5PXfSmmtL6Vs6A_CZEtXCNICq_";
constexpr auto kDeadlineSeconds = 15 * 60;
constexpr auto kDeDustVolatile = 0;

[[nodiscard]] bool IsGram(const QString &master) {
	return master == QLatin1String(Tokens::kGramMaster);
}

[[nodiscard]] std::optional<Address> Parse(const QString &text) {
	return ParseAddress(text.toStdString());
}

[[nodiscard]] QString Format(const Address &address) {
	return QString::fromStdString(FormatAddress(address, true));
}

[[nodiscard]] QJsonObject SliceArg(const CellPtr &cell) {
	return QJsonObject{
		{ u"type"_q, u"slice"_q },
		{ u"value"_q, QString::fromStdString(BocBase64(cell)) },
	};
}

[[nodiscard]] QJsonObject NumArg(const BigUint &value) {
	auto hex = QString();
	if (value.isZero()) {
		hex = u"0"_q;
	} else {
		for (const auto byte : value.bytes()) {
			hex += QString::number(byte, 16).rightJustified(2, '0');
		}
		while (hex.size() > 1 && hex.startsWith('0')) {
			hex.remove(0, 1);
		}
	}
	return QJsonObject{
		{ u"type"_q, u"num"_q },
		{ u"value"_q, u"0x"_q + hex },
	};
}

[[nodiscard]] std::optional<Address> StackAddress(
		const QJsonArray &stack,
		int index) {
	if (index >= stack.size()) {
		return std::nullopt;
	}
	const auto item = stack.at(index).toObject();
	const auto cell = CellFromBase64(
		item.value(u"value"_q).toString().toStdString());
	return cell ? AddressFromCell(cell) : std::nullopt;
}

[[nodiscard]] std::optional<BigUint> StackNum(
		const QJsonArray &stack,
		int index) {
	if (index >= stack.size()) {
		return std::nullopt;
	}
	const auto item = stack.at(index).toObject();
	if (item.value(u"type"_q).toString() != u"num"_q) {
		return std::nullopt;
	}
	return BigUint::FromHex(item.value(u"value"_q).toString().toStdString());
}

[[nodiscard]] CellPtr DeDustAsset(const QString &master) {
	if (IsGram(master)) {
		return DeDustNativeAsset();
	}
	const auto parsed = Parse(master);
	return parsed ? DeDustJettonAsset(*parsed) : nullptr;
}

} // namespace

QString VenueName(Venue venue) {
	switch (venue) {
	case Venue::StonV1: return u"STON.fi v1"_q;
	case Venue::StonV2: return u"STON.fi v2"_q;
	case Venue::DeDust: return u"DeDust"_q;
	}
	Unexpected("Venue in VenueName.");
}

Router::Router(not_null<Main::Session*> session)
: _session(session)
, _api(std::make_unique<Wallet::Api>(session))
, _network(std::make_unique<QNetworkAccessManager>()) {
}

Router::~Router() = default;

void Router::runGet(
		const QString &address,
		const QString &method,
		QJsonArray stack,
		Fn<void(Stack)> done,
		Fn<void()> fail) {
	const auto body = QJsonDocument(QJsonObject{
		{ u"address"_q, address },
		{ u"method"_q, method },
		{ u"stack"_q, stack },
	}).toJson(QJsonDocument::Compact);
	_api->request({
		.post = true,
		.endpoint = u"/api/v3/runGetMethod"_q,
		.payload = body,
	}, crl::guard(this, [=](const QByteArray &json) {
		const auto document = QJsonDocument::fromJson(json);
		const auto object = document.object();
		if (!object.contains(u"exit_code"_q)
			|| object.value(u"exit_code"_q).toInt(-1) != 0) {
			if (fail) {
				fail();
			}
			return;
		}
		done(object.value(u"stack"_q).toArray());
	}), crl::guard(this, [=](const Gram::ApiError &) {
		if (fail) {
			fail();
		}
	}));
}

void Router::quote(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		int slippageBps,
		Fn<void(std::vector<Quote>)> done) {
	const auto generation = ++_generation;
	struct Collected {
		std::vector<Quote> quotes;
		int waiting = 2;
	};
	const auto collected = std::make_shared<Collected>();
	const auto add = crl::guard(this, [=](std::optional<Quote> quote) {
		if (generation != _generation) {
			return;
		}
		if (quote && !quote->ask.isZero()) {
			collected->quotes.push_back(std::move(*quote));
		}
		if (--collected->waiting > 0) {
			return;
		}
		auto &list = collected->quotes;
		std::sort(begin(list), end(list), [](const Quote &a, const Quote &b) {
			return b.ask < a.ask;
		});
		done(std::move(list));
	});
	if (pay == get || offer.isZero()) {
		add(std::nullopt);
		add(std::nullopt);
		return;
	}
	quoteSton(pay, get, offer, slippageBps, add);
	if (IsGram(pay) || IsGram(get)) {
		quoteDeDust(pay, get, offer, add);
	} else {
		add(std::nullopt);
	}
}

void Router::quoteSton(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		int slippageBps,
		Fn<void(std::optional<Quote>)> done) {
	auto query = QUrlQuery();
	query.addQueryItem(
		u"offer_address"_q,
		IsGram(pay) ? QString::fromLatin1(kStonNative) : pay);
	query.addQueryItem(
		u"ask_address"_q,
		IsGram(get) ? QString::fromLatin1(kStonNative) : get);
	query.addQueryItem(
		u"units"_q,
		QString::fromStdString(offer.toDecimal()));
	query.addQueryItem(
		u"slippage_tolerance"_q,
		QString::number(slippageBps / 10000., 'f', 4));
	query.addQueryItem(u"dex_v2"_q, u"true"_q);
	auto url = QUrl(QString::fromLatin1(kStonApi));
	url.setQuery(query);
	auto request = QNetworkRequest(url);
	request.setHeader(
		QNetworkRequest::ContentTypeHeader,
		u"application/json"_q);
	const auto reply = _network->post(request, QByteArray());
	const auto weak = base::make_weak(this);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		if (!weak) {
			return;
		}
		const auto object = QJsonDocument::fromJson(
			reply->readAll()).object();
		const auto router = object.value(u"router"_q).toObject();
		const auto major = router.value(u"major_version"_q).toInt();
		const auto minor = router.value(u"minor_version"_q).toInt();
		const auto type = router.value(u"router_type"_q).toString();
		const auto address = router.value(u"address"_q).toString();
		const auto pton = router.value(u"pton_version"_q).toString();
		const auto v1 = (major == 1 && minor == 0)
			&& (Parse(address) == Parse(QString::fromLatin1(kStonV1Router)));
		const auto v2 = (major == 2 && (minor == 1 || minor == 2))
			&& (pton == u"2.1"_q);
		const auto ask = BigUint::FromDecimal(
			object.value(u"ask_units"_q).toString().toStdString());
		const auto ptonWallet = router.value(
			u"pton_wallet_address"_q).toString();
		const auto askWallet = object.value(
			u"ask_jetton_wallet"_q).toString();
		if (reply->error() != QNetworkReply::NoError
			|| type != u"ConstantProduct"_q
			|| (!v1 && !v2)
			|| !ask
			|| !Parse(address)
			|| !Parse(ptonWallet)
			|| !Parse(askWallet)) {
			done(std::nullopt);
			return;
		}
		done(Quote{
			.venue = v1 ? Venue::StonV1 : Venue::StonV2,
			.offer = offer,
			.ask = *ask,
			.priceImpact = object.value(
				u"price_impact"_q).toString().toDouble(),
			.router = address,
			.ptonWallet = ptonWallet,
			.askRouterWallet = askWallet,
		});
	});
}

void Router::quoteDeDust(
		const QString &pay,
		const QString &get,
		const BigUint &offer,
		Fn<void(std::optional<Quote>)> done) {
	const auto jetton = IsGram(pay) ? get : pay;
	const auto assetIn = DeDustAsset(pay);
	const auto jettonAsset = DeDustAsset(jetton);
	if (!assetIn || !jettonAsset) {
		done(std::nullopt);
		return;
	}
	const auto estimate = [=](const QString &pool) {
		runGet(pool, u"estimate_swap_out"_q, QJsonArray{
			SliceArg(assetIn),
			NumArg(offer),
		}, [=](Stack stack) {
			const auto out = StackNum(stack, 1);
			if (!out || out->isZero()) {
				done(std::nullopt);
				return;
			}
			done(Quote{
				.venue = Venue::DeDust,
				.offer = offer,
				.ask = *out,
				.pool = pool,
			});
		}, [=] { done(std::nullopt); });
	};
	if (const auto i = _dedustPools.find(jetton); i != end(_dedustPools)) {
		estimate(i->second);
		return;
	}
	runGet(QString::fromLatin1(kDeDustFactory), u"get_pool_address"_q,
		QJsonArray{
			NumArg(BigUint(uint64_t(kDeDustVolatile))),
			SliceArg(DeDustNativeAsset()),
			SliceArg(jettonAsset),
		}, crl::guard(this, [=](Stack stack) {
			const auto pool = StackAddress(stack, 0);
			if (!pool) {
				done(std::nullopt);
				return;
			}
			const auto formatted = Format(*pool);
			_dedustPools[jetton] = formatted;
			estimate(formatted);
		}), [=] { done(std::nullopt); });
}

void Router::userJettonWallet(
		const QString &master,
		Fn<void(QString)> done,
		Fn<void()> fail) {
	if (const auto i = _userWallets.find(master); i != end(_userWallets)) {
		done(i->second);
		return;
	}
	const auto user = Parse(_session->wallet().addressFriendly(true));
	if (!user) {
		fail();
		return;
	}
	runGet(master, u"get_wallet_address"_q, QJsonArray{
		SliceArg(AddressCell(*user)),
	}, crl::guard(this, [=](Stack stack) {
		const auto wallet = StackAddress(stack, 0);
		if (!wallet) {
			fail();
			return;
		}
		const auto formatted = Format(*wallet);
		_userWallets[master] = formatted;
		done(formatted);
	}), fail);
}

void Router::build(
		const QString &pay,
		const QString &get,
		const Quote &quote,
		int slippageBps,
		Fn<void(BuiltSwap)> done,
		Fn<void(QString)> fail) {
	const auto user = Parse(_session->wallet().addressFriendly(true));
	if (!user) {
		fail(u"address"_q);
		return;
	}
	const auto minAsk = ApplySlippage(quote.ask, slippageBps);
	const auto deadline = uint32_t(base::unixtime::now() + kDeadlineSeconds);
	const auto finish = [=](Message message) {
		auto attached = IsGram(pay)
			? message.value.sub(quote.offer)
			: message.value;
		done(BuiltSwap{
			.messages = { std::move(message) },
			.minAsk = minAsk,
			.attachedNano = std::move(attached),
		});
	};
	const auto broken = [=] { fail(u"route"_q); };
	switch (quote.venue) {
	case Venue::StonV1:
	case Venue::StonV2: {
		const auto router = Parse(quote.router);
		const auto pton = Parse(quote.ptonWallet);
		const auto askWallet = Parse(quote.askRouterWallet);
		if (!router || !pton || !askWallet) {
			broken();
			return;
		}
		const auto v1 = (quote.venue == Venue::StonV1);
		if (IsGram(pay)) {
			const auto args = StonTonToJetton{
				.routerPtonWallet = *pton,
				.router = *router,
				.askJettonWallet = *askWallet,
				.offer = quote.offer,
				.minAsk = minAsk,
				.user = *user,
				.deadline = deadline,
			};
			finish(v1 ? StonV1TonToJetton(args) : StonV2TonToJetton(args));
			return;
		}
		userJettonWallet(pay, [=](QString wallet) {
			const auto parsed = Parse(wallet);
			if (!parsed) {
				broken();
				return;
			}
			const auto args = StonJettonToAny{
				.userJettonWallet = *parsed,
				.router = *router,
				.askJettonWallet = *askWallet,
				.offer = quote.offer,
				.minAsk = minAsk,
				.user = *user,
				.askNative = IsGram(get),
				.deadline = deadline,
			};
			finish(v1 ? StonV1JettonToAny(args) : StonV2JettonToAny(args));
		}, broken);
	} return;
	case Venue::DeDust: {
		const auto pool = Parse(quote.pool);
		if (!pool) {
			broken();
			return;
		}
		if (IsGram(pay)) {
			finish(DeDustNativeSwap({
				.nativeVault = *Parse(QString::fromLatin1(kDeDustNativeVault)),
				.pool = *pool,
				.amount = quote.offer,
				.limit = minAsk,
				.deadline = deadline,
			}));
			return;
		}
		const auto asset = DeDustAsset(pay);
		if (!asset) {
			broken();
			return;
		}
		userJettonWallet(pay, [=](QString wallet) {
			runGet(
				QString::fromLatin1(kDeDustFactory),
				u"get_vault_address"_q,
				QJsonArray{ SliceArg(asset) },
				[=](Stack stack) {
					const auto vault = StackAddress(stack, 0);
					const auto parsed = Parse(wallet);
					if (!vault || !parsed) {
						broken();
						return;
					}
					finish(DeDustJettonSwap({
						.userJettonWallet = *parsed,
						.jettonVault = *vault,
						.pool = *pool,
						.amount = quote.offer,
						.limit = minAsk,
						.user = *user,
						.deadline = deadline,
					}));
				},
				broken);
		}, broken);
	} return;
	}
	broken();
}

} // namespace Wallet::Swap
