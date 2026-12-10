/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_market.h"

#include "base/flat_map.h"
#include "base/unixtime.h"
#include "gram/api/gram_api_request.h"
#include "lang/lang_instance.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "ui/image/image_prepare.h"
#include "wallet/wallet_api.h"
#include "wallet/wallet_session.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <cmath>

namespace Wallet::Tokens {
namespace {

// Read-only public gramcore routes (nginx on gramanalyzer.xyz, rate limited):
//   /gc/v1/token/<ca>               -> market snapshot (mode=fast)
//   /gc/ohlcv/<pool>/<minute|hour|day>?aggregate=&limit=&token=&currency=usd
constexpr auto kMarketBase = "https://gramanalyzer.xyz/gc"_cs;
constexpr auto kTokenCacheTtl = crl::time(30'000);
constexpr auto kChartCacheTtl = crl::time(60'000);
constexpr auto kHttpTimeout = 20'000;
constexpr auto kGramLogo = ":/gui/art/gram_logo.svg"_cs;

struct CachedToken {
	TokenMeta meta;
	TokenMarket market;
	QString pool;
	crl::time received = 0;
};

struct CachedChart {
	std::vector<ChartPoint> points;
	crl::time received = 0;
};

struct PendingToken {
	std::vector<Fn<void(TokenMeta, TokenMarket)>> done;
	std::vector<Fn<void()>> fail;
};

struct State {
	explicit State(not_null<Main::Session*> session) : api(session) {
	}

	Api api;
	base::flat_map<QString, CachedToken> tokens;
	base::flat_map<QString, PendingToken> pendingTokens;
	base::flat_map<QString, CachedChart> charts;
	base::flat_map<QString, QImage> images;
	base::flat_map<QString, std::vector<Fn<void(QImage)>>> pendingImages;
};

base::flat_map<not_null<Main::Session*>, std::unique_ptr<State>> States;

[[nodiscard]] State &Lookup(not_null<Main::Session*> session) {
	const auto i = States.find(session);
	if (i != end(States)) {
		return *i->second;
	}
	auto &result = States.emplace(
		session,
		std::make_unique<State>(session)).first->second;
	session->lifetime().add([=] {
		States.remove(session);
	});
	return *result;
}

[[nodiscard]] QNetworkAccessManager &Network() {
	// Leaked on purpose: destroying it after QApplication is gone crashes.
	static const auto manager = new QNetworkAccessManager();
	return *manager;
}

void HttpGet(
		const QString &url,
		Fn<void(QByteArray)> done,
		Fn<void()> fail) {
	auto request = QNetworkRequest(QUrl(url));
	request.setHeader(
		QNetworkRequest::UserAgentHeader,
		u"TelegramDesktop-GramWallet"_q);
	request.setTransferTimeout(kHttpTimeout);
	request.setAttribute(
		QNetworkRequest::RedirectPolicyAttribute,
		QNetworkRequest::NoLessSafeRedirectPolicy);
	const auto reply = Network().get(request);
	QObject::connect(reply, &QNetworkReply::finished, [=] {
		reply->deleteLater();
		const auto status = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (reply->error() != QNetworkReply::NoError
			|| status < 200
			|| status >= 300) {
			if (fail) {
				fail();
			}
			return;
		}
		done(reply->readAll());
	});
}

[[nodiscard]] uint16 Crc16(const QByteArray &data) {
	auto crc = uint32(0);
	for (const auto ch : data) {
		crc ^= (uint32(uchar(ch)) << 8);
		for (auto i = 0; i != 8; ++i) {
			crc = (crc & 0x8000) ? ((crc << 1) ^ 0x1021) : (crc << 1);
		}
	}
	return uint16(crc & 0xFFFF);
}

[[nodiscard]] QString Friendly(int workchain, const QByteArray &hash) {
	auto data = QByteArray();
	data.reserve(36);
	data.append(char(0x11)); // bounceable, mainnet
	data.append(char(int8(workchain)));
	data.append(hash);
	const auto crc = Crc16(data);
	data.append(char(crc >> 8));
	data.append(char(crc & 0xFF));
	return QString::fromLatin1(data.toBase64(
		QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

[[nodiscard]] double JsonNumber(const QJsonValue &value) {
	if (value.isDouble()) {
		return value.toDouble();
	} else if (value.isString()) {
		auto ok = false;
		const auto result = value.toString().toDouble(&ok);
		return ok ? result : 0.;
	}
	return 0.;
}

[[nodiscard]] double GramUsd(not_null<Main::Session*> session) {
	return session->appConfig().get<float64>(u"ton_usd_rate"_q, 0.);
}

[[nodiscard]] TokenMeta NativeMeta() {
	return {
		.master = QString::fromLatin1(kGramMaster),
		.symbol = u"GRAM"_q,
		.name = u"Gram"_q,
		.decimals = 9,
	};
}

[[nodiscard]] std::optional<CachedToken> ParseMarketToken(
		const QString &master,
		const QByteArray &json) {
	const auto document = QJsonDocument::fromJson(json);
	const auto token = document.object().value(u"token"_q).toObject();
	if (token.isEmpty()) {
		return std::nullopt;
	}
	auto result = CachedToken();
	result.meta = TokenMeta{
		.master = master,
		.symbol = token.value(u"symbol"_q).toString(),
		.name = token.value(u"name"_q).toString(),
		.decimals = token.value(u"decimals"_q).toInt(9),
		.imageUrl = token.value(u"image_url"_q).toString(),
	};
	if (result.meta.symbol.isEmpty() && result.meta.name.isEmpty()) {
		return std::nullopt;
	}
	result.market = TokenMarket{
		.priceUsd = JsonNumber(token.value(u"price_usd"_q)),
		.priceGram = JsonNumber(token.value(u"price_ton"_q)),
		.change24hPct = JsonNumber(token.value(u"price_change_24h"_q)),
		.mcapUsd = JsonNumber(token.value(u"fdv"_q)),
		.holders = int(JsonNumber(token.value(u"total_holders"_q))),
	};
	result.market.valid = (result.market.priceUsd > 0.);
	result.pool = token.value(u"pair_address"_q).toString();
	result.received = crl::now();
	return result;
}

// Metadata only, through the toncenter proxy, when gramcore is unreachable.
void RequestMasterFallback(
		not_null<Main::Session*> session,
		const QString &master,
		Fn<void(std::optional<CachedToken>)> done) {
	auto &state = Lookup(session);
	state.api.request({
		.post = false,
		.endpoint = u"/api/v3/jetton/masters"_q,
		.query = u"address="_q
			+ Gram::ApiDetails::PercentEncoded(master)
			+ u"&limit=1"_q,
	}, [=](const QByteArray &json) {
		const auto document = QJsonDocument::fromJson(json);
		const auto list = document.object().value(
			u"jetton_masters"_q).toArray();
		if (list.isEmpty()) {
			done(std::nullopt);
			return;
		}
		const auto entry = list.first().toObject();
		const auto content = entry.value(u"jetton_content"_q).toObject();
		auto result = CachedToken();
		result.meta = TokenMeta{
			.master = master,
			.symbol = content.value(u"symbol"_q).toString(),
			.name = content.value(u"name"_q).toString(),
			.decimals = content.value(u"decimals"_q).toString().toInt(),
			.imageUrl = content.value(u"image"_q).toString(),
		};
		if (!result.meta.decimals
			&& !content.contains(u"decimals"_q)) {
			result.meta.decimals = 9;
		}
		result.received = crl::now();
		done(result);
	}, [=](const Gram::ApiError &) {
		done(std::nullopt);
	});
}

void FinishToken(
		not_null<Main::Session*> session,
		const QString &master,
		std::optional<CachedToken> token) {
	auto &state = Lookup(session);
	const auto i = state.pendingTokens.find(master);
	if (i == end(state.pendingTokens)) {
		return;
	}
	auto pending = std::move(i->second);
	state.pendingTokens.erase(i);
	if (token) {
		state.tokens[master] = *token;
		for (const auto &callback : pending.done) {
			callback(token->meta, token->market);
		}
	} else {
		for (const auto &callback : pending.fail) {
			if (callback) {
				callback();
			}
		}
	}
}

[[nodiscard]] QString ChartKey(const QString &master, ChartRange range) {
	return master + u':' + QString::number(int(range));
}

} // namespace

bool IsNative(const QString &master) {
	return master.isEmpty() || (master == QLatin1String(kGramMaster));
}

QString NormalizeAddress(const QString &text) {
	const auto trimmed = text.trimmed();
	if (trimmed == QLatin1String(kGramMaster)) {
		return trimmed;
	}
	const auto colon = trimmed.indexOf(':');
	if (colon > 0) {
		auto ok = false;
		const auto workchain = trimmed.left(colon).toInt(&ok);
		const auto hex = trimmed.mid(colon + 1);
		if (!ok || hex.size() != 64) {
			return QString();
		}
		const auto hash = QByteArray::fromHex(hex.toLatin1());
		return (hash.size() == 32) ? Friendly(workchain, hash) : QString();
	}
	if (trimmed.size() != 48) {
		return QString();
	}
	auto copy = trimmed.toLatin1();
	copy.replace('+', '-').replace('/', '_');
	const auto decoded = QByteArray::fromBase64(
		copy,
		QByteArray::Base64UrlEncoding);
	if (decoded.size() != 36) {
		return QString();
	}
	const auto crc = Crc16(decoded.left(34));
	if (uchar(decoded[34]) != (crc >> 8) || uchar(decoded[35]) != (crc & 0xFF)) {
		return QString();
	}
	return Friendly(int(int8(decoded[1])), decoded.mid(2, 32));
}

void RequestToken(
		not_null<Main::Session*> session,
		const QString &master,
		Fn<void(TokenMeta, TokenMarket)> done,
		Fn<void()> fail) {
	if (IsNative(master)) {
		const auto usd = GramUsd(session);
		done(NativeMeta(), TokenMarket{
			.priceUsd = usd,
			.priceGram = 1.,
			.valid = (usd > 0.),
		});
		return;
	}
	const auto address = NormalizeAddress(master);
	if (address.isEmpty()) {
		if (fail) {
			fail();
		}
		return;
	}
	auto &state = Lookup(session);
	const auto cached = state.tokens.find(address);
	if (cached != end(state.tokens)
		&& (crl::now() - cached->second.received) < kTokenCacheTtl) {
		done(cached->second.meta, cached->second.market);
		return;
	}
	auto &pending = state.pendingTokens[address];
	const auto first = pending.done.empty() && pending.fail.empty();
	pending.done.push_back(std::move(done));
	pending.fail.push_back(std::move(fail));
	if (!first) {
		return;
	}
	const auto weak = base::make_weak(session.get());
	HttpGet(
		kMarketBase.utf16() + u"/v1/token/"_q + address,
		[=](QByteArray json) {
			if (const auto strong = weak.get()) {
				if (auto token = ParseMarketToken(address, json)) {
					FinishToken(strong, address, std::move(token));
				} else {
					RequestMasterFallback(strong, address, [=](auto token) {
						if (const auto strong = weak.get()) {
							FinishToken(strong, address, std::move(token));
						}
					});
				}
			}
		},
		[=] {
			if (const auto strong = weak.get()) {
				RequestMasterFallback(strong, address, [=](auto token) {
					if (const auto strong = weak.get()) {
						FinishToken(strong, address, std::move(token));
					}
				});
			}
		});
}

void RequestChart(
		not_null<Main::Session*> session,
		const QString &master,
		ChartRange range,
		Fn<void(std::vector<ChartPoint>)> done) {
	const auto address = NormalizeAddress(master);
	if (IsNative(master) || address.isEmpty()) {
		done({});
		return;
	}
	auto &state = Lookup(session);
	const auto key = ChartKey(address, range);
	const auto cached = state.charts.find(key);
	if (cached != end(state.charts)
		&& (crl::now() - cached->second.received) < kChartCacheTtl) {
		done(cached->second.points);
		return;
	}
	const auto weak = base::make_weak(session.get());
	const auto load = [=](const QString &pool) {
		if (pool.isEmpty()) {
			done({});
			return;
		}
		const auto [tf, aggregate, limit, span] = [&] {
			switch (range) {
			case ChartRange::Day:
				return std::make_tuple(u"minute"_q, 15, 96, 86400);
			case ChartRange::Week:
				return std::make_tuple(u"hour"_q, 2, 84, 7 * 86400);
			case ChartRange::Month:
				return std::make_tuple(u"hour"_q, 6, 120, 30 * 86400);
			}
			Unexpected("Range in RequestChart.");
		}();
		const auto url = kMarketBase.utf16()
			+ u"/ohlcv/"_q + pool + u'/' + tf
			+ u"?aggregate="_q + QString::number(aggregate)
			+ u"&limit="_q + QString::number(limit)
			+ u"&token="_q + address
			+ u"&currency=usd"_q;
		const auto since = int64(base::unixtime::now()) - span;
		HttpGet(url, [=](QByteArray json) {
			const auto list = QJsonDocument::fromJson(json).object()
				.value(u"data"_q).toObject()
				.value(u"attributes"_q).toObject()
				.value(u"ohlcv_list"_q).toArray();
			auto points = std::vector<ChartPoint>();
			points.reserve(list.size());
			for (const auto &entry : list) {
				const auto row = entry.toArray();
				if (row.size() < 5) {
					continue;
				}
				const auto time = int64(JsonNumber(row[0]));
				const auto close = JsonNumber(row[4]);
				if (time >= since && close > 0.) {
					points.push_back({ .time = time, .usd = close });
				}
			}
			ranges::sort(points, ranges::less(), &ChartPoint::time);
			if (const auto strong = weak.get()) {
				Lookup(strong).charts[key] = CachedChart{
					.points = points,
					.received = crl::now(),
				};
			}
			done(std::move(points));
		}, [=] {
			done({});
		});
	};
	const auto token = state.tokens.find(address);
	if (token != end(state.tokens)) {
		load(token->second.pool);
		return;
	}
	RequestToken(session, address, [=](TokenMeta, TokenMarket) {
		if (const auto strong = weak.get()) {
			const auto &tokens = Lookup(strong).tokens;
			const auto i = tokens.find(address);
			load((i != end(tokens)) ? i->second.pool : QString());
		}
	}, [=] {
		done({});
	});
}

void RequestTokenImage(
		not_null<Main::Session*> session,
		const QString &master,
		int size,
		Fn<void(QImage)> done) {
	const auto ratio = style::DevicePixelRatio();
	const auto native = IsNative(master);
	const auto address = native
		? QString::fromLatin1(kGramMaster)
		: NormalizeAddress(master);
	const auto key = address + u':' + QString::number(size);
	auto &state = Lookup(session);
	if (const auto i = state.images.find(key); i != end(state.images)) {
		done(i->second);
		return;
	}
	const auto weak = base::make_weak(session.get());
	const auto finish = [=](QImage image) {
		const auto strong = weak.get();
		if (!image.isNull()) {
			image = Images::Circle(image.scaled(
				QSize(size, size) * ratio,
				Qt::IgnoreAspectRatio,
				Qt::SmoothTransformation).convertToFormat(
					QImage::Format_ARGB32_Premultiplied));
			image.setDevicePixelRatio(ratio);
		}
		if (!strong) {
			done(image);
			return;
		}
		auto &state = Lookup(strong);
		if (!image.isNull()) {
			state.images[key] = image;
		}
		auto callbacks = base::take(state.pendingImages[key]);
		state.pendingImages.remove(key);
		for (const auto &callback : callbacks) {
			callback(image);
		}
	};
	auto &pending = state.pendingImages[key];
	pending.push_back(std::move(done));
	if (pending.size() > 1) {
		return;
	}
	if (native) {
		finish(Images::Read({
			.path = kGramLogo.utf16(),
			.maxSize = QSize(size, size) * ratio,
		}).image);
		return;
	}
	RequestToken(session, address, [=](TokenMeta meta, TokenMarket) {
		if (meta.imageUrl.isEmpty() || !weak) {
			finish(QImage());
			return;
		}
		auto url = meta.imageUrl;
		if (url.startsWith(u"ipfs://"_q)) {
			url = u"https://ipfs.io/ipfs/"_q + url.mid(7);
		}
		HttpGet(url, [=](QByteArray bytes) {
			finish(Images::Read({
				.content = bytes,
				.maxSize = QSize(size, size) * ratio * 2,
			}).image);
		}, [=] {
			finish(QImage());
		});
	}, [=] {
		finish(QImage());
	});
}

void RequestBalances(
		not_null<Main::Session*> session,
		Fn<void(std::vector<TokenBalance>)> done) {
	const auto owner = session->wallet().address();
	if (!owner || owner->isEmpty()) {
		done({});
		return;
	}
	auto &state = Lookup(session);
	const auto weak = base::make_weak(session.get());
	state.api.request({
		.post = false,
		.endpoint = u"/api/v3/jetton/wallets"_q,
		.query = u"owner_address="_q
			+ Gram::ApiDetails::PercentEncoded(*owner)
			+ u"&exclude_zero_balance=true&limit=100&offset=0"_q,
	}, [=](const QByteArray &json) {
		const auto strong = weak.get();
		if (!strong) {
			return;
		}
		const auto root = QJsonDocument::fromJson(json).object();
		const auto wallets = root.value(u"jetton_wallets"_q).toArray();
		const auto metadata = root.value(u"metadata"_q).toObject();
		struct Collect {
			std::vector<TokenBalance> list;
			int waiting = 0;
			Fn<void(std::vector<TokenBalance>)> done;
		};
		const auto collect = std::make_shared<Collect>();
		collect->done = done;
		for (const auto &entry : wallets) {
			const auto object = entry.toObject();
			const auto master = NormalizeAddress(
				object.value(u"jetton"_q).toString());
			const auto units = object.value(u"balance"_q).toString();
			if (master.isEmpty() || units.isEmpty() || units == u"0"_q) {
				continue;
			}
			auto balance = TokenBalance{
				.meta = TokenMeta{ .master = master },
				.walletAddress = NormalizeAddress(
					object.value(u"address"_q).toString()),
				.balanceUnits = units,
			};
			// toncenter's own metadata, used until the market answers.
			const auto raw = object.value(u"jetton"_q).toString();
			const auto info = metadata.value(raw).toObject()
				.value(u"token_info"_q).toArray();
			if (!info.isEmpty()) {
				const auto first = info.first().toObject();
				balance.meta.symbol = first.value(u"symbol"_q).toString();
				balance.meta.name = first.value(u"name"_q).toString();
				balance.meta.imageUrl = first.value(u"image"_q).toString();
				const auto extra = first.value(u"extra"_q).toObject();
				const auto decimals = extra.value(u"decimals"_q);
				balance.meta.decimals = decimals.isString()
					? decimals.toString().toInt()
					: decimals.isDouble()
					? decimals.toInt()
					: 9;
			}
			collect->list.push_back(std::move(balance));
		}
		const auto finish = [=] {
			auto list = std::move(collect->list);
			const auto value = [](const TokenBalance &balance) {
				return UnitsToAmount(
					balance.balanceUnits,
					balance.meta.decimals) * balance.market.priceUsd;
			};
			ranges::sort(list, [&](const auto &a, const auto &b) {
				return value(a) > value(b);
			});
			collect->done(std::move(list));
		};
		collect->waiting = int(collect->list.size());
		if (!collect->waiting) {
			finish();
			return;
		}
		for (auto i = 0, count = collect->waiting; i != count; ++i) {
			const auto master = collect->list[i].meta.master;
			const auto apply = [=](
					std::optional<TokenMeta> meta,
					TokenMarket market) {
				auto &balance = collect->list[i];
				if (meta) {
					const auto keepDecimals = balance.meta.decimals;
					if (!meta->symbol.isEmpty()) {
						balance.meta.symbol = meta->symbol;
					}
					if (!meta->name.isEmpty()) {
						balance.meta.name = meta->name;
					}
					if (!meta->imageUrl.isEmpty()) {
						balance.meta.imageUrl = meta->imageUrl;
					}
					balance.meta.decimals = meta->decimals
						? meta->decimals
						: keepDecimals;
				}
				balance.market = market;
				if (!--collect->waiting) {
					finish();
				}
			};
			RequestToken(strong, master, [=](TokenMeta meta, TokenMarket m) {
				apply(meta, m);
			}, [=] {
				apply(std::nullopt, TokenMarket());
			});
		}
	}, [=](const Gram::ApiError &) {
		done({});
	});
}

double UnitsToAmount(const QString &units, int decimals) {
	auto ok = false;
	const auto value = units.toDouble(&ok);
	return ok ? (value / std::pow(10., decimals)) : 0.;
}

QString FormatTokenAmount(double value) {
	const auto locale = QLocale();
	if (value >= 1'000'000'000.) {
		return locale.toString(value / 1'000'000'000., 'f', 2) + u"B"_q;
	} else if (value >= 1'000'000.) {
		return locale.toString(value / 1'000'000., 'f', 2) + u"M"_q;
	} else if (value >= 1000.) {
		return locale.toString(value, 'f', 0);
	} else if (value >= 1.) {
		return locale.toString(value, 'f', 2);
	} else if (value <= 0.) {
		return u"0"_q;
	}
	return locale.toString(value, 'g', 3);
}

QString FormatUsd(double value) {
	const auto locale = QLocale();
	if (value >= 1'000'000'000.) {
		return u"$"_q + locale.toString(value / 1e9, 'f', 2) + u"B"_q;
	} else if (value >= 1'000'000.) {
		return u"$"_q + locale.toString(value / 1e6, 'f', 2) + u"M"_q;
	} else if (value >= 10'000.) {
		return u"$"_q + locale.toString(value / 1e3, 'f', 1) + u"K"_q;
	}
	return u"$"_q + locale.toString(value, 'f', 2);
}

QString FormatPrice(double usd) {
	if (usd <= 0.) {
		return u"—"_q;
	} else if (usd >= 1.) {
		return u"$"_q + QLocale().toString(usd, 'f', 2);
	}
	// $0.0₄344 style for tiny prices, like the wallet amounts elsewhere.
	const auto zeros = int(std::floor(-std::log10(usd)));
	const auto digits = int(std::round(usd * std::pow(10., zeros + 3)));
	auto significant = QString::number(digits);
	while (significant.size() > 1 && significant.endsWith(u'0')) {
		significant.chop(1);
	}
	if (zeros >= 4) {
		static const auto sub = std::array<QChar, 10>{ {
			QChar(0x2080), QChar(0x2081), QChar(0x2082), QChar(0x2083),
			QChar(0x2084), QChar(0x2085), QChar(0x2086), QChar(0x2087),
			QChar(0x2088), QChar(0x2089),
		} };
		auto count = QString();
		for (const auto ch : QString::number(zeros)) {
			count.append(sub[ch.digitValue()]);
		}
		return u"$0.0"_q + count + significant;
	}
	return u"$0."_q + QString(zeros, u'0') + significant;
}

QString FormatChange(double pct) {
	const auto sign = (pct > 0.) ? u"+"_q : (pct < 0.) ? u"−"_q : QString();
	return sign + QLocale().toString(std::abs(pct), 'f', 2) + u'%';
}

QString Localized(const QString &english, const char *russian) {
	const auto id = Lang::GetInstance().id();
	return (id == u"ru"_q || id.startsWith(u"ru-"_q))
		? QString::fromUtf8(russian)
		: english;
}

} // namespace Wallet::Tokens
