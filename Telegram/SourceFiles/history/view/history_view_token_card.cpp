/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_token_card.h"

#include "base/timer.h"
#include "base/weak_ptr.h"
#include "core/click_handler_types.h"
#include "dialogs/ui/dialogs_pill.h"
#include "lang/lang_instance.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/inner_dropdown.h"
#include "ui/widgets/shadow.h"
#include "ui/qt_object_factory.h"
#include "wallet/wallet_tokens_api.h"
#include "mainwindow.h"
#include "window/main_window.h"
#include "window/window_session_controller.h"
#include "styles/style_widgets.h"
#include "styles/style_wallet.h"

#include <QtGui/QCursor>
#include <QtGui/QLinearGradient>
#include <QtGui/QPainterPath>

namespace HistoryView {
namespace {

using namespace Wallet::Tokens;

constexpr auto kShowDelay = crl::time(350);
constexpr auto kHideDelay = crl::time(350);

// Card geometry in unscaled pixels.
// Gram Wallet look: the card is a small "Money" window - window
// background, radius 14, the chart in a dark island pill like the
// "Earn" entry, and the two wallet pill buttons at the bottom.
constexpr auto kWidth = 300;
constexpr auto kRadius = 14;
constexpr auto kPadding = 14;
constexpr auto kAvatar = 36;
constexpr auto kHeaderSkip = 12;
constexpr auto kPlatePadding = 10;
constexpr auto kPlateRadius = 12;
constexpr auto kChartHeight = 96;
constexpr auto kRangeSkip = 6;
constexpr auto kRangeHeight = 20;
constexpr auto kButtonsSkip = 12;
constexpr auto kButtonsGap = 10;

[[nodiscard]] int S(int value) {
	return style::ConvertScale(value);
}

// The fork's strings are not in the cloud language packs yet.
[[nodiscard]] QString Ru(const QString &english, const char *russian) {
	const auto id = Lang::GetInstance().id();
	return (id == u"ru"_q || id.startsWith(u"ru-"_q))
		? QString::fromUtf8(russian)
		: english;
}

// The dropdown paints only its shadow; the card paints its own
// rounded wallet background with a bigger radius.
[[nodiscard]] const style::InnerDropdown &CardDropdownStyle() {
	static const auto result = [] {
		auto copy = st::defaultInnerDropdown;
		copy.bg = st::transparent;
		return copy;
	}();
	return result;
}

// ---- ticker -> jetton master registry ----

[[nodiscard]] QString TickerKey(QString tag) {
	if (tag.startsWith('$')) {
		tag = tag.mid(1);
	}
	auto result = QString();
	for (const auto ch : tag) {
		if (ch.isLetterOrNumber()) {
			result.append(ch.toUpper());
		}
	}
	return result;
}

base::flat_map<QString, QString> &Tickers() {
	static auto result = [] {
		auto map = base::flat_map<QString, QString>();
		map.emplace(u"USDT"_q, u"EQCxE6mUtQJKFnGfaROTKOt1lZbDiiX1kCixRv7Nw2Id_sDs"_q);
		map.emplace(u"NOT"_q, u"EQAvlWFDxGF2lXm67y4yzC17wYKD9A0guwPkMs1gOsM__NOT"_q);
		map.emplace(u"DOGS"_q, u"EQCvxJy4eG8hyHBFsZ7eePxrRsUQSFE_jpptRAYBmcG_DOGS"_q);
		map.emplace(u"UTYA"_q, u"EQBaCgUwOoc6gHCNln_oJzb0mVs79YG7wYoavh-o1ItaneLA"_q);
		return map;
	}();
	return result;
}

void RememberTicker(const TokenMeta &meta) {
	const auto key = TickerKey(meta.symbol);
	if (!key.isEmpty() && !meta.master.isEmpty()) {
		Tickers()[key] = meta.master;
	}
}

// The wallet's own jettons are the most likely cashtags; ask once.
void EnsureBalancesKnown(not_null<Main::Session*> session) {
	static auto asked = base::flat_set<uint64>();
	if (!asked.emplace(session->uniqueId()).second) {
		return;
	}
	RequestBalances(session, [](std::vector<TokenBalance> list) {
		for (const auto &balance : list) {
			RememberTicker(balance.meta);
		}
	});
}

[[nodiscard]] QString MasterForTicker(const QString &tag) {
	const auto i = Tickers().find(TickerKey(tag));
	return (i != end(Tickers())) ? i->second : QString();
}

// ---- formatting ----

[[nodiscard]] QString FormatPrice(double usd) {
	if (usd <= 0.) {
		return u"$0"_q;
	} else if (usd >= 1.) {
		return u"$"_q + QString::number(usd, 'f', 2);
	}
	// $0.0000344 -> $0.0₄344, as the wallet shows small prices.
	auto digits = QString::number(usd, 'f', 12);
	const auto dot = digits.indexOf('.');
	auto zeros = 0;
	for (auto i = dot + 1; i < digits.size() && digits[i] == '0'; ++i) {
		++zeros;
	}
	const auto significant = digits.mid(dot + 1 + zeros, 3);
	if (zeros >= 4) {
		static const auto sub = QString::fromUtf8("₀₁₂₃₄₅₆₇₈₉");
		auto count = QString();
		for (const auto ch : QString::number(zeros)) {
			count.append(sub[ch.unicode() - '0']);
		}
		return u"$0.0"_q + count + significant;
	}
	return u"$0."_q + QString(zeros, '0') + significant;
}

[[nodiscard]] QString FormatUsdShort(double usd) {
	const auto one = [](double value, const char *suffix) {
		return u"$"_q
			+ QString::number(value, 'f', (value >= 100.) ? 0 : 1)
			+ QString::fromLatin1(suffix);
	};
	if (usd >= 1e9) {
		return one(usd / 1e9, "B");
	} else if (usd >= 1e6) {
		return one(usd / 1e6, "M");
	} else if (usd >= 1e3) {
		return one(usd / 1e3, "K");
	}
	return u"$"_q + QString::number(usd, 'f', 0);
}

[[nodiscard]] QString FormatChange(double pct) {
	const auto sign = (pct >= 0.) ? u"+"_q : QString::fromUtf8("\xe2\x88\x92");
	return sign + QString::number(std::abs(pct), 'f', 2) + '%';
}

// ---- card content ----

class Content final : public Ui::RpWidget {
public:
	Content(
		QWidget *parent,
		not_null<Main::Session*> session,
		TokenMeta meta,
		TokenMarket market,
		Fn<void(bool buy)> action);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	int resizeGetHeight(int newWidth) override;

private:
	[[nodiscard]] int plateTop() const;
	[[nodiscard]] QRect plateRect() const;
	[[nodiscard]] int chartTop() const;
	[[nodiscard]] int rangeTop() const;
	[[nodiscard]] QRect rangeRect(int index) const;
	[[nodiscard]] QString rangeText(int index) const;
	void setRange(ChartRange range);
	void paintChart(Painter &p, QRect rect);

	const not_null<Main::Session*> _session;
	const TokenMeta _meta;
	const TokenMarket _market;
	ChartRange _range = ChartRange::Day;
	base::flat_map<ChartRange, std::vector<ChartPoint>> _charts;
	QImage _image;
	int _rangeOver = -1;
	Ui::RoundButton *_buy = nullptr;
	Ui::RoundButton *_sell = nullptr;
	Ui::BoxShadow _plateShadow;

};

Content::Content(
	QWidget *parent,
	not_null<Main::Session*> session,
	TokenMeta meta,
	TokenMarket market,
	Fn<void(bool buy)> action)
: RpWidget(parent)
, _session(session)
, _meta(std::move(meta))
, _market(market)
, _plateShadow(st::walletInfoIslandShadow) {
	setMouseTracking(true);

	_buy = Ui::CreateChild<Ui::RoundButton>(
		this,
		rpl::single(Ru(tr::lng_gram_card_buy(tr::now), "Купить")),
		st::walletSendButton);
	_sell = Ui::CreateChild<Ui::RoundButton>(
		this,
		rpl::single(Ru(tr::lng_gram_card_sell(tr::now), "Продать")),
		st::walletSendButton);
	for (const auto button : { _buy, _sell }) {
		button->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
	}
	_buy->setClickedCallback([=] { action(true); });
	_sell->setClickedCallback([=] { action(false); });

	const auto size = S(kAvatar) * style::DevicePixelRatio();
	RequestTokenImage(_session, _meta.master, size, crl::guard(this, [=](
			QImage image) {
		_image = std::move(image);
		_image.setDevicePixelRatio(style::DevicePixelRatio());
		update();
	}));
	setRange(ChartRange::Day);
	resizeToWidth(S(kWidth));
}

int Content::plateTop() const {
	return S(kPadding) + S(kAvatar) + S(kHeaderSkip);
}

int Content::chartTop() const {
	return plateTop() + S(kPlatePadding);
}

int Content::rangeTop() const {
	return chartTop() + S(kChartHeight) + S(kRangeSkip);
}

QRect Content::plateRect() const {
	const auto bottom = rangeTop() + S(kRangeHeight) + S(kPlatePadding) / 2;
	return QRect(
		S(kPadding),
		plateTop(),
		width() - 2 * S(kPadding),
		bottom - plateTop());
}

int Content::resizeGetHeight(int newWidth) {
	const auto inner = newWidth - 2 * S(kPadding);
	const auto half = (inner - S(kButtonsGap)) / 2;
	const auto plateBottom = rangeTop()
		+ S(kRangeHeight)
		+ S(kPlatePadding) / 2;
	const auto buttonsTop = plateBottom + S(kButtonsSkip);
	_buy->setFullWidth(half);
	_sell->setFullWidth(half);
	_buy->moveToLeft(S(kPadding), buttonsTop, newWidth);
	_sell->moveToLeft(
		S(kPadding) + half + S(kButtonsGap),
		buttonsTop,
		newWidth);
	return buttonsTop + _buy->height() + S(kPadding);
}

QString Content::rangeText(int index) const {
	switch (index) {
	case 0: return Ru(tr::lng_gram_card_range_day(tr::now), "24ч");
	case 1: return Ru(tr::lng_gram_card_range_week(tr::now), "7д");
	}
	return Ru(tr::lng_gram_card_range_month(tr::now), "30д");
}

QRect Content::rangeRect(int index) const {
	const auto &font = st::semiboldFont;
	auto left = S(kPadding) + S(kPlatePadding);
	for (auto i = 0; i != index; ++i) {
		left += font->width(rangeText(i)) + S(16);
	}
	return QRect(left, rangeTop(), font->width(rangeText(index)), S(kRangeHeight));
}

void Content::setRange(ChartRange range) {
	_range = range;
	update();
	if (_charts.contains(range)) {
		return;
	}
	RequestChart(_session, _meta.master, range, crl::guard(this, [=](
			std::vector<ChartPoint> points) {
		_charts[range] = std::move(points);
		update();
	}));
}

void Content::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	PainterHighQualityEnabler hq(p);

	const auto padding = S(kPadding);
	const auto avatar = S(kAvatar);
	const auto right = width() - padding;

	// Wallet window background and the dark island pill for the chart.
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBg);
	p.drawRoundedRect(rect(), S(kRadius), S(kRadius));
	Dialogs::PaintPillBackground(
		p,
		_plateShadow,
		plateRect(),
		S(kPlateRadius));

	// Header: avatar, name / $TICKER, price / change.
	const auto avatarRect = QRect(padding, padding, avatar, avatar);
	if (!_image.isNull()) {
		p.drawImage(avatarRect, _image);
	} else {
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawEllipse(avatarRect);
	}

	const auto chartIt = _charts.find(_range);
	const auto points = (chartIt != end(_charts))
		? &chartIt->second
		: nullptr;
	const auto change = (points && points->size() > 1 && points->front().usd > 0.)
		? (points->back().usd / points->front().usd - 1.) * 100.
		: (_range == ChartRange::Day ? _market.change24hPct : 0.);
	const auto up = (change >= 0.);

	const auto price = FormatPrice(_market.priceUsd);
	const auto changeText = FormatChange(change);
	const auto priceWidth = std::max(
		st::semiboldFont->width(price),
		st::normalFont->width(changeText));
	const auto textLeft = padding + avatar + S(10);
	const auto textWidth = right - priceWidth - S(10) - textLeft;
	const auto nameTop = padding + (avatar - st::semiboldFont->height - st::normalFont->height) / 2;

	p.setFont(st::semiboldFont);
	p.setPen(st::windowBoldFg);
	p.drawTextLeft(
		textLeft,
		nameTop,
		width(),
		st::semiboldFont->elided(_meta.name, textWidth));
	p.drawTextRight(padding, nameTop, width(), price);

	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawTextLeft(
		textLeft,
		nameTop + st::semiboldFont->height,
		width(),
		st::normalFont->elided(u"$"_q + _meta.symbol.toUpper(), textWidth));
	p.setPen(up ? st::boxTextFgGood : st::boxTextFgError);
	p.drawTextRight(
		padding,
		nameTop + st::semiboldFont->height,
		width(),
		changeText);

	// Chart.
	const auto plate = plateRect();
	const auto chartRect = QRect(
		plate.x() + S(kPlatePadding),
		chartTop(),
		plate.width() - 2 * S(kPlatePadding),
		S(kChartHeight));
	if (points && points->size() > 1) {
		paintChart(p, chartRect);
	} else {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			chartRect,
			points
				? Ru(tr::lng_gram_card_no_chart(tr::now), "Графика пока нет")
				: Ru(tr::lng_gram_card_loading(tr::now), "Загрузка…"),
			style::al_center);
	}

	// Range switch and market cap.
	p.setFont(st::semiboldFont);
	const auto current = (_range == ChartRange::Day)
		? 0
		: (_range == ChartRange::Week)
		? 1
		: 2;
	for (auto i = 0; i != 3; ++i) {
		const auto rect = rangeRect(i);
		p.setPen((i == current)
			? st::windowActiveTextFg
			: (i == _rangeOver)
			? st::windowSubTextFgOver
			: st::windowSubTextFg);
		p.drawText(rect, rangeText(i), style::al_left);
	}
	if (_market.mcapUsd > 0.) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(
				chartRect.x(),
				rangeTop(),
				chartRect.width(),
				S(kRangeHeight)),
			u"MC "_q + FormatUsdShort(_market.mcapUsd),
			style::al_right);
	}
}

void Content::paintChart(Painter &p, QRect rect) {
	const auto &points = _charts[_range];
	auto low = points.front().usd;
	auto high = low;
	for (const auto &point : points) {
		low = std::min(low, point.usd);
		high = std::max(high, point.usd);
	}
	const auto span = (high > low) ? (high - low) : 1.;
	const auto inset = S(3);
	const auto count = int(points.size());
	auto line = QPainterPath();
	for (auto i = 0; i != count; ++i) {
		const auto x = rect.x() + rect.width() * double(i) / (count - 1);
		const auto y = rect.y() + inset
			+ (rect.height() - 2 * inset) * (1. - (points[i].usd - low) / span);
		if (i) {
			line.lineTo(x, y);
		} else {
			line.moveTo(x, y);
		}
	}
	const auto up = (points.back().usd >= points.front().usd);
	const auto color = (up ? st::boxTextFgGood : st::boxTextFgError)->c;

	auto fill = line;
	fill.lineTo(rect.x() + rect.width(), rect.y() + rect.height());
	fill.lineTo(rect.x(), rect.y() + rect.height());
	fill.closeSubpath();
	auto gradient = QLinearGradient(0, rect.y(), 0, rect.y() + rect.height());
	auto top = color;
	top.setAlphaF(0.28);
	auto bottom = color;
	bottom.setAlphaF(0.);
	gradient.setColorAt(0., top);
	gradient.setColorAt(1., bottom);
	p.setPen(Qt::NoPen);
	p.setBrush(gradient);
	p.drawPath(fill);

	auto pen = QPen(color);
	pen.setWidthF(style::ConvertScaleExact(1.6));
	pen.setCapStyle(Qt::RoundCap);
	pen.setJoinStyle(Qt::RoundJoin);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	p.drawPath(line);
}

void Content::mouseMoveEvent(QMouseEvent *e) {
	auto over = -1;
	for (auto i = 0; i != 3; ++i) {
		if (rangeRect(i).contains(e->pos())) {
			over = i;
		}
	}
	if (_rangeOver != over) {
		_rangeOver = over;
		setCursor((over >= 0) ? style::cur_pointer : style::cur_default);
		update();
	}
}

void Content::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton || _rangeOver < 0) {
		return;
	}
	setRange((_rangeOver == 0)
		? ChartRange::Day
		: (_rangeOver == 1)
		? ChartRange::Week
		: ChartRange::Month);
}

void Content::leaveEventHook(QEvent *e) {
	if (_rangeOver >= 0) {
		_rangeOver = -1;
		setCursor(style::cur_default);
		update();
	}
	RpWidget::leaveEventHook(e);
}

// ---- the one card on screen ----

[[nodiscard]] Window::SessionController *WindowUnderCursor(
		not_null<Main::Session*> session) {
	const auto global = QCursor::pos();
	for (const auto &controller : session->windows()) {
		const auto widget = controller->widget();
		if (widget->isVisible()
			&& widget->geometry().contains(global)) {
			return controller;
		}
	}
	return session->tryResolveWindow();
}

class Manager final {
public:
	void hover(
		not_null<Main::Session*> session,
		const QString &key,
		const QString &master,
		bool active);

private:
	void resolve();
	void show(TokenMeta meta, TokenMarket market);
	void hideIfLeft();
	[[nodiscard]] bool cursorOverCard() const;

	base::Timer _showTimer{ [=] { resolve(); } };
	base::Timer _hideTimer{ [=] { hideIfLeft(); } };
	Main::Session *_session = nullptr;
	QString _hoveredKey;
	QString _hoveredMaster;
	QString _shownKey;
	QPointer<Ui::InnerDropdown> _card;
	uint64 _requestId = 0;

};

Manager &Instance() {
	// Leaked on purpose: timers must not outlive the application.
	static const auto result = new Manager();
	return *result;
}

void Manager::hover(
		not_null<Main::Session*> session,
		const QString &key,
		const QString &master,
		bool active) {
	if (active) {
		_session = session;
		_hoveredKey = key;
		_hoveredMaster = master;
		_hideTimer.cancel();
		if (_card && _shownKey == key) {
			_card->otherEnter();
			return;
		}
		_showTimer.callOnce(kShowDelay);
	} else if (_hoveredKey == key) {
		_hoveredKey = QString();
		_showTimer.cancel();
		if (_card) {
			_hideTimer.callOnce(kHideDelay);
		}
	}
}

void Manager::resolve() {
	if (_hoveredKey.isEmpty() || !_session) {
		return;
	}
	const auto key = _hoveredKey;
	const auto requestId = ++_requestId;
	const auto session = _session;
	RequestToken(session, _hoveredMaster, [=](
			TokenMeta meta,
			TokenMarket market) {
		RememberTicker(meta);
		if (_requestId == requestId && _hoveredKey == key) {
			_shownKey = key;
			show(std::move(meta), market);
		}
	}, nullptr);
}

void Manager::show(TokenMeta meta, TokenMarket market) {
	if (_card) {
		_card->hideFast(); // Deletes itself through the hidden callback.
	}
	const auto controller = WindowUnderCursor(_session);
	if (!controller) {
		return;
	}
	const auto parent = controller->widget()->bodyWidget();
	const auto weak = base::make_weak(controller);
	const auto master = meta.master;
	const auto card = Ui::CreateChild<Ui::InnerDropdown>(
		parent,
		CardDropdownStyle());
	_card = card;
	const auto action = [=](bool buy) {
		if (const auto strong = weak.get()) {
			if (_card) {
				_card->hideAnimated();
			}
			if (buy) {
				OpenSwap(strong, QString::fromLatin1(kGramMaster), master);
			} else {
				OpenSwap(strong, master, QString::fromLatin1(kGramMaster));
			}
		}
	};
	card->setOwnedWidget(object_ptr<Content>(
		card,
		_session,
		std::move(meta),
		market,
		action));
	card->resizeToContent();
	card->setHiddenCallback([=] {
		card->deleteLater();
	});

	// Above the hovered link, below it when the window top is too close.
	const auto padding = card->st().padding;
	const auto cursor = parent->mapFromGlobal(QCursor::pos());
	const auto above = cursor.y()
		- S(14)
		- card->height()
		+ padding.bottom();
	const auto below = cursor.y() + S(16) - padding.top();
	const auto useAbove = (above >= 0);
	const auto x = std::clamp(
		cursor.x() - S(40) - padding.left(),
		-padding.left(),
		std::max(
			-padding.left(),
			parent->width() - card->width() + padding.right()));
	card->move(x, useAbove ? above : below);
	card->showAnimated(useAbove
		? Ui::PanelAnimation::Origin::BottomLeft
		: Ui::PanelAnimation::Origin::TopLeft);
	card->raise();
}

bool Manager::cursorOverCard() const {
	if (!_card || _card->isHidden()) {
		return false;
	}
	const auto local = _card->mapFromGlobal(QCursor::pos());
	return _card->rect().marginsRemoved(_card->st().padding).contains(local);
}

void Manager::hideIfLeft() {
	if (_card && _hoveredKey != _shownKey && !cursorOverCard()) {
		_card->hideAnimated();
	}
}

} // namespace

void TokenCardLinkHover(
		not_null<Main::Session*> session,
		const ClickHandlerPtr &handler,
		bool active) {
	if (!handler) {
		return;
	}
	const auto type = handler->getTextEntity().type;
	if (type == EntityType::TonAddress) {
		const auto address = static_cast<TonAddressClickHandler*>(
			handler.get())->address();
		const auto master = NormalizeAddress(address);
		if (!master.isEmpty()) {
			Instance().hover(session, u"a:"_q + master, master, active);
		}
	} else if (type == EntityType::Cashtag) {
		EnsureBalancesKnown(session);
		const auto tag = handler->dragText();
		const auto master = MasterForTicker(tag);
		if (!master.isEmpty()) {
			Instance().hover(session, u"c:"_q + TickerKey(tag), master, active);
		}
	}
}

void TokenCardAddressClick(
		not_null<Window::SessionController*> controller,
		const QString &address,
		Fn<void()> fallback) {
	const auto master = NormalizeAddress(address);
	if (master.isEmpty()) {
		fallback();
		return;
	}
	const auto weak = base::make_weak(controller);
	RequestToken(&controller->session(), master, [=](
			TokenMeta meta,
			TokenMarket) {
		RememberTicker(meta);
		if (const auto strong = weak.get()) {
			OpenSwap(strong, QString::fromLatin1(kGramMaster), meta.master);
		}
	}, [=] {
		if (weak.get()) {
			fallback();
		}
	});
}

bool TokenCardCashtagClick(
		not_null<Window::SessionController*> controller,
		const QString &tag) {
	EnsureBalancesKnown(&controller->session());
	const auto master = MasterForTicker(tag);
	if (master.isEmpty()) {
		return false;
	}
	OpenSwap(controller, QString::fromLatin1(kGramMaster), master);
	return true;
}

} // namespace HistoryView
