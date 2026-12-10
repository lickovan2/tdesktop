/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_swap.h"

#include "base/timer.h"
#include "dialogs/ui/dialogs_pill.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "main/session/session_show.h"
#include "ui/effects/animations.h"
#include "ui/effects/animation_value.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/round_rect.h"
#include "ui/text/text_utilities.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/padding_wrap.h"
#include "ui/wrap/table_layout.h"
#include "ui/wrap/vertical_layout.h"
#include "wallet/wallet_content.h"
#include "wallet/wallet_market.h"
#include "wallet/wallet_panel.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_swap_routes.h"
#include "wallet/wallet_tokens_api.h"
#include "wallet/wallet_ton_connect.h"
#include "wallet/wallet_ton_connect_request.h"
#include "wallet/wallet_ton_connect_request_box.h"
#include "wallet/wallet_unlock.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_giveaway.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_widgets.h"
#include "styles/style_wallet.h"

#include "wallet_engine.hpp"

#include <QtCore/QUuid>

#include <cmath>

namespace Wallet {
namespace {

namespace engine = wallet_engine;
using Gram::CellKit::BigUint;
using Swap::Quote;

constexpr auto kQuoteDelay = crl::time(350);
constexpr auto kDefaultSlippageBps = 100;
constexpr auto kGramDecimals = 9;

[[nodiscard]] QString GramMaster() {
	return QString::fromLatin1(Tokens::kGramMaster);
}

[[nodiscard]] bool IsGram(const QString &master) {
	return master == GramMaster();
}

[[nodiscard]] QString FormatUnits(const BigUint &units, int decimals) {
	const auto full = QString::fromStdString(units.toAmount(decimals, decimals));
	const auto dot = full.indexOf('.');
	if (dot < 0) {
		return full;
	}
	const auto integer = full.left(dot);
	if (integer != u"0"_q) {
		const auto keep = (integer.size() >= 4) ? 2 : 4;
		return QString::fromStdString(units.toAmount(decimals, keep));
	}
	auto zeros = 0;
	for (auto i = dot + 1; i < full.size() && full[i] == '0'; ++i) {
		++zeros;
	}
	return QString::fromStdString(units.toAmount(decimals, zeros + 4));
}

[[nodiscard]] QString FormatNumber(double value) {
	if (value <= 0.) {
		return u"0"_q;
	} else if (value >= 1000.) {
		return QString::number(value, 'f', 2);
	} else if (value >= 1.) {
		return QString::number(value, 'f', 4);
	}
	auto digits = 4;
	auto scaled = value;
	while (scaled < 1. && digits < 18) {
		scaled *= 10.;
		++digits;
	}
	auto result = QString::number(value, 'f', digits);
	while (result.endsWith('0')) {
		result.chop(1);
	}
	return result;
}

[[nodiscard]] QString VenueDomain(Swap::Venue venue) {
	return (venue == Swap::Venue::DeDust) ? u"dedust.io"_q : u"ston.fi"_q;
}

struct TokenView {
	QString master;
	QString symbol;
	QString name;
	int decimals = kGramDecimals;
	QImage image;
	BigUint balance;
	bool balanceKnown = false;
	bool metaKnown = false;
	double priceUsd = 0.;
	bool marketRequested = false;
};

[[nodiscard]] QString L(const QString &english, const char *russian) {
	return Tokens::Localized(english, russian);
}

void SetDisabledLook(not_null<Ui::RoundButton*> button, bool disabled) {
	if (disabled) {
		button->clearState();
	}
	button->setDisabled(disabled);
	button->setAttribute(Qt::WA_TransparentForMouseEvents, disabled);
	const auto &st = button->st();
	button->setTextFgOverride(disabled
		? std::make_optional(anim::color(st.textBg, st.textFg, 0.5))
		: std::nullopt);
}

void PaintTokenImage(QPainter &p, QRect rect, const QImage &image) {
	if (!image.isNull()) {
		p.drawImage(rect, image);
	} else {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawEllipse(rect);
	}
}

// Logo, symbol and a small down chevron; a soft pill shows on hover only,
// so at rest the chip reads as plain content of the card.
class TokenChip final : public Ui::AbstractButton {
public:
	explicit TokenChip(QWidget *parent) : AbstractButton(parent) {
		setToken(QString(), QImage());
	}

	void setToken(const QString &symbol, const QImage &image) {
		_symbol = symbol.isEmpty() ? u"..."_q : symbol;
		_image = image;
		const auto &font = st::walletSwapSymbolFont;
		resize(
			st::walletSwapChipHeight
				+ style::ConvertScale(14)
				+ font->width(_symbol)
				+ st::walletSwapChipArrow.width(),
			st::walletSwapChipHeight);
		update();
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		if (isOver() || isDown()) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			const auto radius = height() / 2.;
			p.drawRoundedRect(rect(), radius, radius);
		}
		const auto size = st::walletSwapChipLogo;
		const auto inset = (height() - size) / 2;
		PaintTokenImage(p, QRect(inset, inset, size, size), _image);
		const auto &font = st::walletSwapSymbolFont;
		p.setFont(font);
		p.setPen(st::windowBoldFg);
		const auto textLeft = inset + size + style::ConvertScale(8);
		p.drawText(
			textLeft,
			(height() - font->height) / 2 + font->ascent,
			_symbol);
		const auto &arrow = st::walletSwapChipArrow;
		arrow.paint(
			p,
			textLeft + font->width(_symbol) + style::ConvertScale(4),
			(height() - arrow.height()) / 2,
			width());
	}

	QString _symbol;
	QImage _image;

};

// One side of the pair on a rounded plate: caption and balance on top,
// token chip and the amount in one row, the dollar value under the amount.
class SideCard final : public Ui::RpWidget {
public:
	SideCard(QWidget *parent, bool paying)
	: RpWidget(parent)
	, _shadow(st::walletInfoIslandShadow)
	, _extend(_shadow.extend())
	, _chip(Ui::CreateChild<TokenChip>(this))
	, _balance(Ui::CreateChild<Ui::FlatLabel>(
		this,
		QString(),
		st::walletSwapBalanceLabel)) {
		if (paying) {
			_field = Ui::CreateChild<Ui::InputField>(
				this,
				st::walletSwapAmountField,
				rpl::single(u"0"_q));
		} else {
			_amount = Ui::CreateChild<Ui::FlatLabel>(
				this,
				u"0"_q,
				st::walletSwapAmountLabel);
			_amount->setTextColorOverride(st::windowSubTextFg->c);
		}
		resize(width(), countHeight());
	}

	[[nodiscard]] not_null<TokenChip*> chip() const {
		return _chip;
	}
	[[nodiscard]] Ui::InputField *field() const {
		return _field;
	}
	[[nodiscard]] not_null<Ui::FlatLabel*> balance() const {
		return _balance;
	}
	void setCaption(const QString &caption) {
		_caption = caption;
		update();
	}
	void setAmount(const QString &amount, bool placeholder) {
		if (_amount) {
			_amount->setText(amount);
			_amount->setTextColorOverride(placeholder
				? std::make_optional(st::windowSubTextFg->c)
				: std::nullopt);
			layout();
		}
	}
	void setValue(const QString &usd, const QString &impact, bool bad) {
		_usd = usd;
		_impact = impact;
		_impactBad = bad;
		update();
	}
	void relayout() {
		layout();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return countHeight();
	}

	void resizeEvent(QResizeEvent *e) override {
		RpWidget::resizeEvent(e);
		layout();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto plate = rect().marginsRemoved(_extend);
		Dialogs::PaintPillBackground(
			p,
			_shadow,
			plate,
			st::walletSwapCardRadius);
		const auto &padding = st::walletSwapCardPadding;
		const auto &font = st::walletSwapCaptionFont;
		p.setFont(font);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			plate.x() + padding.left(),
			plate.y() + padding.top() + font->ascent,
			_caption);
		const auto bottom = plate.y() + plate.height() - padding.bottom();
		const auto baseline = bottom - font->height + font->ascent;
		auto x = plate.x() + plate.width() - padding.right();
		if (!_impact.isEmpty()) {
			p.setPen(_impactBad ? st::boxTextFgError : st::windowSubTextFg);
			x -= font->width(_impact);
			p.drawText(x, baseline, _impact);
			x -= font->spacew * 2;
		}
		if (!_usd.isEmpty()) {
			p.setPen(st::windowSubTextFg);
			x -= font->width(_usd);
			p.drawText(x, baseline, _usd);
		}
	}

private:
	[[nodiscard]] int countHeight() const {
		const auto &padding = st::walletSwapCardPadding;
		const auto line = st::walletSwapCaptionFont->height;
		return _extend.top()
			+ padding.top()
			+ line
			+ style::ConvertScale(6)
			+ st::walletSwapChipHeight
			+ style::ConvertScale(2)
			+ line
			+ padding.bottom()
			+ _extend.bottom();
	}

	void layout() {
		const auto plate = rect().marginsRemoved(_extend);
		const auto &padding = st::walletSwapCardPadding;
		const auto line = st::walletSwapCaptionFont->height;
		const auto left = plate.x() + padding.left();
		const auto right = plate.x() + plate.width() - padding.right();
		const auto rowTop = plate.y() + padding.top() + line
			+ style::ConvertScale(6);
		_balance->resizeToNaturalWidth(std::max(right - left, 1));
		_balance->moveToLeft(
			right - _balance->width(),
			plate.y() + padding.top() + (line - _balance->height()) / 2,
			width());
		// The chip's hover pill reaches past the text column on the left.
		const auto chipInset = (st::walletSwapChipHeight
			- st::walletSwapChipLogo) / 2;
		_chip->moveToLeft(left - chipInset, rowTop, width());
		const auto amountLeft = left - chipInset + _chip->width()
			+ style::ConvertScale(12);
		const auto available = std::max(right - amountLeft, 1);
		if (_field) {
			_field->resize(available, st::walletSwapChipHeight);
			_field->moveToLeft(amountLeft, rowTop, width());
		} else if (_amount) {
			_amount->resizeToNaturalWidth(available);
			_amount->moveToLeft(
				right - _amount->width(),
				rowTop + (st::walletSwapChipHeight - _amount->height()) / 2,
				width());
		}
	}

	Ui::BoxShadow _shadow;
	QMargins _extend;
	const not_null<TokenChip*> _chip;
	const not_null<Ui::FlatLabel*> _balance;
	Ui::InputField *_field = nullptr;
	Ui::FlatLabel *_amount = nullptr;
	QString _caption;
	QString _usd;
	QString _impact;
	bool _impactBad = false;

};

// The round accent button on the seam between the two cards. A ring of the
// box background separates it from both plates; the arrows turn half a
// circle on every switch.
class FlipButton final : public Ui::AbstractButton {
public:
	explicit FlipButton(QWidget *parent) : AbstractButton(parent) {
		const auto side = st::walletSwapFlipSize
			+ 2 * st::walletSwapFlipBorder;
		resize(side, side);
	}

	void turn() {
		const auto from = _target;
		_target += 180.;
		_rotation.start(
			[=] { update(); },
			from,
			_target,
			crl::time(220),
			anim::easeOutCubic);
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawEllipse(rect());
		const auto border = st::walletSwapFlipBorder;
		const auto inner = rect().marginsRemoved(
			{ border, border, border, border });
		p.setBrush(isOver() ? st::activeButtonBgOver : st::activeButtonBg);
		p.drawEllipse(inner);

		const auto angle = _rotation.value(_target);
		p.translate(QRectF(inner).center());
		p.rotate(angle);
		auto pen = QPen(st::activeButtonFg->c);
		pen.setWidthF(style::ConvertScaleExact(1.8));
		pen.setCapStyle(Qt::RoundCap);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		const auto u = style::ConvertScaleExact(1.);
		const auto h = 6. * u;
		const auto gap = 3. * u;
		const auto head = 2.6 * u;
		// Down arrow on the left, up arrow on the right.
		p.drawLine(QPointF(-gap, -h), QPointF(-gap, h));
		p.drawLine(QPointF(-gap, h), QPointF(-gap - head, h - head));
		p.drawLine(QPointF(-gap, h), QPointF(-gap + head, h - head));
		p.drawLine(QPointF(gap, h), QPointF(gap, -h));
		p.drawLine(QPointF(gap, -h), QPointF(gap - head, -h + head));
		p.drawLine(QPointF(gap, -h), QPointF(gap + head, -h + head));
	}

	Ui::Animations::Simple _rotation;
	float64 _target = 0.;

};

// A row of the details plate: menu icon, label, value and a chevron.
class DetailRow final : public Ui::RippleButton {
public:
	DetailRow(QWidget *parent, const style::icon &icon)
	: RippleButton(parent, st::defaultRippleAnimation)
	, _icon(icon) {
		resize(width(), st::walletSwapRowHeight);
	}

	void setText(const QString &label, const QString &value) {
		_label = label;
		_value = value;
		update();
	}
	void setChevronAngle(float64 angle) {
		_chevron = angle;
		update();
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		paintRipple(p, 0, 0);
		_icon.paint(
			p,
			st::walletSwapRowIconLeft,
			(height() - _icon.height()) / 2,
			width());
		const auto &chevron = st::walletSwapRowChevron;
		const auto chevronLeft = width()
			- st::walletSwapRowRight
			- chevron.width();
		p.save();
		p.translate(
			chevronLeft + chevron.width() / 2.,
			height() / 2.);
		p.rotate(_chevron);
		chevron.paint(
			p,
			-chevron.width() / 2,
			-chevron.height() / 2,
			chevron.width());
		p.restore();
		const auto right = chevronLeft - style::ConvertScale(6);
		const auto left = st::walletSwapRowTextLeft;
		const auto valueWidth = std::min(
			st::normalFont->width(_value),
			std::max(right - left - style::ConvertScale(80), 0));
		const auto baseline = (height() - st::normalFont->height) / 2
			+ st::normalFont->ascent;
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			right - valueWidth,
			baseline,
			st::normalFont->elided(_value, valueWidth));
		p.setPen(st::windowBoldFg);
		p.drawText(
			left,
			baseline,
			st::normalFont->elided(
				_label,
				std::max(right - valueWidth - style::ConvertScale(8) - left, 0)));
	}

	const style::icon &_icon;
	QString _label;
	QString _value;
	float64 _chevron = 0.;

};

// Rounded plate for the details rows with thin separators between them.
class DetailsPlate final : public Ui::VerticalLayout {
public:
	explicit DetailsPlate(QWidget *parent)
	: VerticalLayout(parent)
	, _shadow(st::walletInfoIslandShadow)
	, _extend(_shadow.extend()) {
		paintOn([=](QPainter &p) {
			const auto plate = rect().marginsRemoved(_extend);
			Dialogs::PaintPillBackground(
				p,
				_shadow,
				plate,
				st::walletSwapCardRadius);
			for (const auto row : _separated) {
				if (row->isHidden() || !row->height()) {
					continue;
				}
				p.fillRect(
					plate.x() + st::walletSwapRowTextLeft,
					row->y(),
					plate.width() - st::walletSwapRowTextLeft,
					st::lineWidth,
					st::shadowFg);
			}
		});
	}

	[[nodiscard]] QMargins extend() const {
		return _extend;
	}
	void separateAbove(not_null<QWidget*> row) {
		_separated.push_back(row);
	}

private:
	Ui::BoxShadow _shadow;
	QMargins _extend;
	std::vector<not_null<QWidget*>> _separated;

};

// A venue that lost to the best one, under the expanded route row.
class VenueRow final : public Ui::RpWidget {
public:
	VenueRow(QWidget *parent, QString name, QString amount)
	: RpWidget(parent)
	, _name(std::move(name))
	, _amount(std::move(amount)) {
		resize(width(), st::walletSwapVenueHeight);
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto &font = st::walletSwapCaptionFont;
		const auto baseline = (height() - font->height) / 2 + font->ascent;
		const auto right = width()
			- st::walletSwapRowRight
			- st::walletSwapRowChevron.width()
			- style::ConvertScale(6);
		p.setFont(font);
		p.setPen(st::windowSubTextFg);
		p.drawText(st::walletSwapRowTextLeft, baseline, _name);
		p.drawText(right - font->width(_amount), baseline, _amount);
	}

	QString _name;
	QString _amount;

};

class TokenRow final : public Ui::RippleButton {
public:
	TokenRow(QWidget *parent, const TokenView &token)
	: RippleButton(parent, st::defaultRippleAnimation)
	, _token(token) {
		resize(width(), st::walletSwapTokenRowHeight);
	}

private:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		if (isOver()) {
			p.fillRect(rect(), st::windowBgRipple);
		}
		paintRipple(p, 0, 0);
		const auto size = st::walletSwapTokenLogo;
		const auto left = st::walletSwapCardMargin.left()
			+ st::walletSwapCardPadding.left();
		PaintTokenImage(
			p,
			QRect(left, (height() - size) / 2, size, size),
			_token.image);
		const auto textLeft = left + size + style::ConvertScale(12);
		const auto right = width()
			- st::walletSwapCardMargin.right()
			- st::walletSwapCardPadding.right();
		const auto balance = _token.balanceKnown
			? FormatUnits(_token.balance, _token.decimals)
			: QString();
		const auto usd = (_token.balanceKnown && _token.priceUsd > 0.)
			? u"$"_q + QString::number(
				_token.balance.toDouble()
					/ std::pow(10., _token.decimals)
					* _token.priceUsd,
				'f',
				2)
			: QString();
		const auto sideWidth = std::max(
			st::semiboldFont->width(balance),
			st::normalFont->width(usd));
		const auto textWidth = std::max(
			right - textLeft - sideWidth - style::ConvertScale(8),
			0);
		const auto top = (height()
			- st::semiboldFont->height
			- st::normalFont->height) / 2;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			textLeft,
			top + st::semiboldFont->ascent,
			st::semiboldFont->elided(
				_token.name.isEmpty() ? _token.symbol : _token.name,
				textWidth));
		if (!balance.isEmpty()) {
			p.drawText(
				right - st::semiboldFont->width(balance),
				top + st::semiboldFont->ascent,
				balance);
		}
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		const auto second = top + st::semiboldFont->height
			+ st::normalFont->ascent;
		p.drawText(
			textLeft,
			second,
			st::normalFont->elided(_token.symbol, textWidth));
		if (!usd.isEmpty()) {
			p.drawText(right - st::normalFont->width(usd), second, usd);
		}
	}

	TokenView _token;

};

struct SwapState {
	explicit SwapState(not_null<Main::Session*> session)
	: router(session) {
	}

	Swap::Router router;
	QString pay;
	QString get;
	base::flat_map<QString, TokenView> tokens;
	rpl::event_stream<> tokensChanged;
	std::vector<Quote> quotes;
	rpl::event_stream<> quotesChanged;
	BigUint offer;
	bool offerValid = false;
	bool quoting = false;
	int slippageBps = kDefaultSlippageBps;
	rpl::event_stream<> slippageChanged;
	base::Timer quoteTimer;
	base::unique_qptr<Ui::PopupMenu> menu;
	bool building = false;
};

void LoadToken(
		not_null<Main::Session*> session,
		not_null<SwapState*> state,
		const QString &master,
		QPointer<QWidget> guard) {
	if (master.isEmpty()) {
		return;
	}
	auto &token = state->tokens[master];
	if (token.master.isEmpty()) {
		token.master = master;
		if (IsGram(master)) {
			token.symbol = u"GRAM"_q;
			token.name = u"Gram"_q;
			token.decimals = kGramDecimals;
			token.metaKnown = true;
			token.balance = BigUint(uint64_t(
				std::max(session->wallet().balanceNano(), int64(0))));
			token.balanceKnown = true;
		}
	}
	if (!token.marketRequested) {
		token.marketRequested = true;
		Tokens::RequestToken(session, master, [=](
				Tokens::TokenMeta meta,
				Tokens::TokenMarket market) {
			if (!guard) {
				return;
			}
			auto &entry = state->tokens[master];
			if (!entry.metaKnown) {
				entry.symbol = meta.symbol;
				entry.name = meta.name;
				entry.decimals = meta.decimals;
				entry.metaKnown = true;
			}
			if (market.valid) {
				entry.priceUsd = market.priceUsd;
			}
			state->tokensChanged.fire({});
		});
	}
	if (token.image.isNull()) {
		Tokens::RequestTokenImage(
			session,
			master,
			st::walletSwapTokenLogo * style::DevicePixelRatio(),
			[=](QImage image) {
				if (!guard) {
					return;
				}
				state->tokens[master].image = std::move(image);
				state->tokensChanged.fire({});
			});
	}
}

void LoadBalances(
		not_null<Main::Session*> session,
		not_null<SwapState*> state,
		QPointer<QWidget> guard) {
	Tokens::RequestBalances(session, [=](
			std::vector<Tokens::TokenBalance> list) {
		if (!guard) {
			return;
		}
		for (const auto &entry : list) {
			const auto units = BigUint::FromDecimal(
				entry.balanceUnits.toStdString());
			auto &token = state->tokens[entry.meta.master];
			token.master = entry.meta.master;
			token.symbol = entry.meta.symbol;
			token.name = entry.meta.name;
			token.decimals = entry.meta.decimals;
			token.metaKnown = true;
			token.balance = units.value_or(BigUint());
			token.balanceKnown = units.has_value();
			LoadToken(session, state, entry.meta.master, guard);
		}
		state->tokensChanged.fire({});
	});
}

void ShowTokenPicker(
		std::shared_ptr<Main::SessionShow> show,
		not_null<SwapState*> state,
		QPointer<QWidget> guard,
		Fn<void(QString)> chosen) {
	const auto session = &show->session();
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setStyle(st::walletSwapBox);
		box->setWidth(st::boxWideWidth);
		box->setTitle(rpl::single(
			L(tr::lng_gram_swap_choose(tr::now), "Выберите токен")));
		box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
		const auto search = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::walletSwapSearchField,
				rpl::single(L(
					tr::lng_gram_swap_search(tr::now),
					"Поиск или адрес жетона"))),
			st::walletSwapSearchMargin);
		const auto list = box->addRow(
			object_ptr<Ui::VerticalLayout>(box),
			style::margins());
		Ui::AddSkip(box->verticalLayout(), st::walletSwapCardsSkip);
		const auto rebuild = [=] {
			const auto query = search->getLastText().trimmed();
			const auto lower = query.toLower();
			const auto address = Tokens::NormalizeAddress(query);
			if (!address.isEmpty()
				&& !state->tokens.contains(address)
				&& guard) {
				LoadToken(session, state, address, guard);
			}
			list->clear();
			auto ordered = std::vector<QString>();
			for (const auto &[master, token] : state->tokens) {
				if (!IsGram(master)) {
					ordered.push_back(master);
				}
			}
			const auto value = [&](const QString &master) {
				const auto &token = state->tokens[master];
				return token.balanceKnown
					? (token.balance.toDouble()
						/ std::pow(10., token.decimals)
						* token.priceUsd)
					: 0.;
			};
			ranges::sort(ordered, [&](const QString &a, const QString &b) {
				return value(a) > value(b);
			});
			ordered.insert(begin(ordered), GramMaster());
			for (const auto &master : ordered) {
				const auto i = state->tokens.find(master);
				if (i == end(state->tokens)) {
					continue;
				}
				const auto &token = i->second;
				const auto matches = query.isEmpty()
					|| (master == address)
					|| token.symbol.toLower().contains(lower)
					|| token.name.toLower().contains(lower);
				if (!matches || !token.metaKnown) {
					continue;
				}
				const auto row = list->add(
					object_ptr<TokenRow>(list, token),
					style::margins());
				row->setClickedCallback([=] {
					chosen(master);
					box->closeBox();
				});
			}
			list->resizeToWidth(box->verticalLayout()->width());
		};
		search->changes() | rpl::on_next(rebuild, search->lifetime());
		state->tokensChanged.events() | rpl::on_next([=] {
			rebuild();
		}, box->lifetime());
		rebuild();
		box->setFocusCallback([=] { search->setFocusFast(); });
	}));
}

void ShowSwapConfirm(
		std::shared_ptr<Main::SessionShow> show,
		const Swap::BuiltSwap &built,
		Swap::Venue venue,
		Fn<void()> sent) {
	const auto session = &show->session();
	const auto operationId = QUuid::createUuid().toString(
		QUuid::WithoutBraces).toStdString();
	auto messages = std::vector<engine::SendMessage>();
	for (const auto &message : built.messages) {
		messages.push_back(engine::SendMessage{
			.destination = Gram::CellKit::FormatAddress(message.to, true),
			.amount = engine::SendAmount(engine::SendAmount::kExact{
				.nanograms = message.value.toDecimal(),
			}),
			.body = engine::SendMessageBody(
				engine::SendMessageBody::kRawPayload{
					.boc = Gram::CellKit::BocBase64(message.body),
				}),
			.bounce = true,
			.state_init = std::nullopt,
		});
	}
	const auto request = engine::SendRequest{
		.operation_id = operationId,
		.force = false,
		.intent = engine::SendIntent{
			.expiration = engine::SendExpiration(
				engine::SendExpiration::kEngineDefault{}),
			.messages = std::move(messages),
		},
	};
	auto converted = TonConnectTransferFromEngine(request);
	if (!converted) {
		show->showToast(tr::lng_gram_swap_failed(tr::now));
		return;
	}
	const auto transfer = std::make_shared<const TonConnectTransfer>(
		std::move(*converted));
	const auto name = Swap::VenueName(venue);
	const auto domain = VenueDomain(venue);

	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		struct Flow {
			rpl::variable<TonConnectRequestBoxState> state;
			rpl::lifetime previewLifetime;
			rpl::lifetime idle;
			rpl::lifetime keyLifetime;
			std::shared_ptr<const PreparedSend> prepared;
			uint64 owner = 0;
			bool busy = false;
			Fn<void()> preview;
		};
		const auto flow = box->lifetime().make_state<Flow>();
		flow->state = TonConnectRequestBoxState{
			.phase = TonConnectRequestPhase::Confirm,
			.name = name,
			.domain = domain,
			.transfer = transfer,
			.feeLoading = true,
		};
		flow->owner = session->wallet().createPreviewOwner(
			flow->previewLifetime);
		const auto weak = QPointer<QWidget>(box.get());
		flow->preview = [=] {
			session->wallet().estimateTonConnect(
				flow->owner,
				transfer,
				crl::guard(box, [=](FeeResult result) {
					if (flow->busy) {
						return;
					}
					flow->prepared = ApplyTonConnectPreview(
						session,
						std::move(result),
						flow->state,
						flow->idle,
						[=] { flow->preview(); });
				}));
		};
		const auto setBusy = [=](bool busy, QString error = QString()) {
			flow->busy = busy;
			auto now = flow->state.current();
			now.busy = busy;
			now.error = error;
			flow->state = std::move(now);
		};
		const auto confirm = [=] {
			if (flow->busy || !flow->prepared) {
				return;
			}
			setBusy(true);
			AcquireWalletKey(
				show,
				[=] { return weak != nullptr; },
				flow->keyLifetime,
				crl::guard(box, [=](KeyAuthorization auth) {
					if (!auth.grant) {
						setBusy(false);
						return;
					}
					auto &wallet = session->wallet();
					const auto refusal = wallet.sendRefusal(
						flow->prepared,
						auth);
					if (refusal != SendError::None) {
						setBusy(false, SendErrorText(
							refusal,
							TransferMinNanos(session)));
						return;
					}
					wallet.sendTonConnect(
						std::move(auth),
						flow->prepared,
						TonConnectSendLink{
							.operationId = operationId,
							.handoff = [](const QString &) { return true; },
						},
						crl::guard(box, [=](TonConnectSendResult result) {
							if (result.error == SendError::None
								&& !result.signedBoc.isEmpty()) {
								show->showToast(
									tr::lng_gram_swap_sent(tr::now));
								box->closeBox();
								if (sent) {
									sent();
								}
								return;
							}
							setBusy(false, SendErrorText(
								result.error,
								TransferMinNanos(session)));
						}),
						[=](SendError error) {
							if (error == SendError::KeyChanged
								&& show->valid()) {
								ShowWalletKeyChanged(show);
							}
						});
				}));
		};
		TonConnectRequestBox(box, TonConnectRequestBoxArgs{
			.session = session,
			.state = flow->state.value(),
			.confirm = confirm,
			.decline = [=] { box->closeBox(); },
		});
		flow->preview();
	}));
}

void SwapBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Main::SessionShow> show,
		QString pay,
		QString get) {
	const auto session = &show->session();
	box->setStyle(st::walletSwapBox);
	box->setWidth(st::boxWideWidth);
	box->setTitle(rpl::single(L(tr::lng_gram_swap_title(tr::now), "Обмен")));
	const auto russian = (L(u"en"_q, "ru") == u"ru"_q);

	const auto state = box->lifetime().make_state<SwapState>(session);
	state->pay = pay.isEmpty() ? GramMaster() : pay;
	state->get = get;
	if (state->get == state->pay) {
		state->get = QString();
	}
	const auto guard = QPointer<QWidget>(box.get());
	LoadToken(session, state, state->pay, guard);
	LoadToken(session, state, state->get, guard);
	LoadToken(session, state, GramMaster(), guard);
	LoadBalances(session, state, guard);

	const auto container = box->verticalLayout();
	const auto token = [=](const QString &master) -> const TokenView* {
		const auto i = state->tokens.find(master);
		return (i != end(state->tokens)) ? &i->second : nullptr;
	};

	// Plates paint their own shadow inside their rect, so every outer
	// margin gives back what the shadow takes.
	const auto extend = Ui::BoxShadow(st::walletInfoIslandShadow).extend();
	const auto &cardMargin = st::walletSwapCardMargin;
	const auto plateMargin = [&](int top, int bottom) {
		return style::margins(
			cardMargin.left() - extend.left(),
			top - extend.top(),
			cardMargin.right() - extend.right(),
			bottom);
	};

	const auto payCard = container->add(
		object_ptr<SideCard>(container, true),
		plateMargin(cardMargin.top(), 0));
	const auto getCard = container->add(
		object_ptr<SideCard>(container, false),
		plateMargin(st::walletSwapCardsSkip, 0));
	const auto amount = payCard->field();
	payCard->setCaption(L(tr::lng_gram_swap_pay(tr::now), "Отдаёте"));
	getCard->setCaption(
		L(tr::lng_gram_swap_receive(tr::now), "Получаете"));

	const auto flip = Ui::CreateChild<FlipButton>(container.get());
	rpl::combine(
		payCard->geometryValue(),
		getCard->geometryValue()
	) | rpl::on_next([=](QRect payGeometry, QRect getGeometry) {
		const auto seam = (payGeometry.y()
			+ payGeometry.height()
			- extend.bottom()
			+ getGeometry.y()
			+ extend.top()) / 2;
		flip->moveToLeft(
			(container->width() - flip->width()) / 2,
			seam - flip->height() / 2,
			container->width());
		flip->raise();
	}, flip->lifetime());

	// Details: the route and the slippage, nothing else.
	const auto details = container->add(
		object_ptr<DetailsPlate>(container),
		plateMargin(st::walletSwapDetailsSkip, 0));
	const auto rowMargin = style::margins(
		extend.left(),
		0,
		extend.right(),
		0);
	Ui::AddSkip(details, extend.top());
	const auto routeRow = details->add(
		object_ptr<DetailRow>(details, st::walletSwapIconRoute),
		rowMargin);
	const auto venues = details->add(
		object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
			details,
			object_ptr<Ui::VerticalLayout>(details)),
		rowMargin);
	venues->hide(anim::type::instant);
	const auto slipRow = details->add(
		object_ptr<DetailRow>(details, st::walletSwapIconSlippage),
		rowMargin);
	details->separateAbove(slipRow);
	Ui::AddSkip(details, extend.bottom());

	const auto submitWrap = container->add(
		object_ptr<Ui::FixedHeightWidget>(
			container,
			st::walletSendButton.height),
		st::walletSwapButtonMargin);
	const auto submit = Ui::CreateChild<Ui::RoundButton>(
		submitWrap,
		rpl::single(QString()),
		st::walletSendButton);
	submit->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
	submitWrap->widthValue() | rpl::on_next([=](int width) {
		submit->setFullWidth(width);
		submit->moveToLeft(0, 0, width);
	}, submit->lifetime());

	const auto routesShown = box->lifetime().make_state<bool>(false);

	const auto balanceText = [=](const TokenView &view, bool link) {
		const auto value = FormatUnits(view.balance, view.decimals)
			+ ' '
			+ view.symbol;
		auto marked = link
			? Ui::Text::Link(value)
			: TextWithEntities{ value };
		return russian
			? TextWithEntities{ u"Баланс: "_q }.append(std::move(marked))
			: tr::lng_gram_swap_balance(
				tr::now,
				lt_amount,
				std::move(marked),
				tr::marked);
	};
	const auto usdText = [=](const BigUint &units, const TokenView &view) {
		if (view.priceUsd <= 0.) {
			return QString();
		}
		const auto usd = units.toDouble()
			/ std::pow(10., view.decimals)
			* view.priceUsd;
		return u"\xe2\x89\x88 $"_q + QString::number(usd, 'f', 2);
	};

	const auto refreshTokens = [=] {
		const auto payToken = token(state->pay);
		const auto getToken = token(state->get);
		payCard->chip()->setToken(
			payToken ? payToken->symbol : QString(),
			payToken ? payToken->image : QImage());
		getCard->chip()->setToken(
			getToken
				? getToken->symbol
				: L(tr::lng_gram_swap_choose(tr::now), "Выберите токен"),
			getToken ? getToken->image : QImage());
		if (payToken && payToken->balanceKnown) {
			payCard->balance()->setMarkedText(balanceText(*payToken, true));
		} else {
			payCard->balance()->setText(QString());
		}
		if (getToken && getToken->balanceKnown) {
			getCard->balance()->setMarkedText(balanceText(*getToken, false));
		} else {
			getCard->balance()->setText(QString());
		}
		payCard->relayout();
		getCard->relayout();
	};

	const auto refreshQuote = [=] {
		const auto payToken = token(state->pay);
		const auto getToken = token(state->get);
		const auto best = state->quotes.empty()
			? nullptr
			: &state->quotes.front();

		// Amounts and their dollar value.
		if (getToken && best) {
			getCard->setAmount(
				u"\xe2\x89\x88 "_q + FormatUnits(best->ask, getToken->decimals),
				false);
		} else {
			getCard->setAmount(u"0"_q, true);
		}
		payCard->setValue(
			(payToken && state->offerValid)
				? usdText(state->offer, *payToken)
				: QString(),
			QString(),
			false);
		const auto impact = best ? (best->priceImpact * 100.) : 0.;
		const auto impactText = (impact > 1.)
			? (russian
				? (u"влияние на цену \xe2\x88\x92"_q
					+ QString::number(impact, 'f', 1) + '%')
				: tr::lng_gram_swap_impact(
					tr::now,
					lt_percent,
					u"\xe2\x88\x92"_q + QString::number(impact, 'f', 1) + '%'))
			: QString();
		getCard->setValue(
			(getToken && best) ? usdText(best->ask, *getToken) : QString(),
			impactText,
			impact > 1.);

		// Route and the venues that lost to it.
		const auto routeLabel = L(tr::lng_gram_swap_route(tr::now), "Маршрут");
		if (best) {
			routeRow->setText(
				routeLabel + u": "_q + Swap::VenueName(best->venue),
				L(tr::lng_gram_swap_best(tr::now), "лучший"));
		} else {
			routeRow->setText(routeLabel, u"\xe2\x80\x94"_q);
		}
		const auto inner = venues->entity();
		while (inner->count()) {
			delete inner->widgetAt(0);
		}
		if (best && getToken) {
			for (auto i = 1; i < int(state->quotes.size()); ++i) {
				const auto &other = state->quotes[i];
				inner->add(object_ptr<VenueRow>(
					inner,
					Swap::VenueName(other.venue),
					FormatUnits(other.ask, getToken->decimals)
						+ ' '
						+ getToken->symbol));
			}
			if (state->quotes.size() > 1) {
				Ui::AddSkip(inner, st::walletSwapCardsSkip / 2);
			}
		}
		inner->resizeToWidth(details->width()
			- extend.left()
			- extend.right());
		const auto expandable = best && (state->quotes.size() > 1);
		if (!expandable) {
			*routesShown = false;
		}
		venues->toggle(*routesShown, anim::type::normal);
		routeRow->setChevronAngle(*routesShown ? 90. : 0.);

		const auto slippage = QString::number(state->slippageBps / 100.)
			+ '%';
		slipRow->setText(
			L(tr::lng_gram_swap_slippage(tr::now), "Проскальзывание")
				+ u": "_q
				+ slippage,
			QString());

		// Everything the user has to do next lives in the one button.
		auto text = QString();
		auto enabled = false;
		if (!getToken) {
			text = L(tr::lng_gram_swap_choose(tr::now), "Выберите токен");
		} else if (!state->offerValid) {
			text = L(tr::lng_gram_swap_enter(tr::now), "Введите сумму");
		} else if (state->quoting || state->building) {
			text = L(
				tr::lng_gram_swap_quoting(tr::now),
				"Ищем лучший курс\xe2\x80\xa6");
		} else if (payToken
			&& payToken->balanceKnown
			&& payToken->balance < state->offer) {
			text = russian
				? (u"Недостаточно "_q + payToken->symbol)
				: tr::lng_gram_swap_insufficient(
					tr::now,
					lt_symbol,
					payToken->symbol);
		} else if (!best) {
			text = L(
				tr::lng_gram_swap_no_route(tr::now),
				"Нет пула для этой пары");
		} else {
			text = L(tr::lng_gram_swap_button(tr::now), "Обменять");
			enabled = true;
		}
		submit->setText(rpl::single(text));
		SetDisabledLook(submit, !enabled);
	};

	const auto requestQuote = [=] {
		const auto payToken = token(state->pay);
		const auto getToken = token(state->get);
		state->quotes.clear();
		const auto parsed = (payToken && payToken->metaKnown)
			? BigUint::FromAmount(
				amount->getLastText().toStdString(),
				payToken->decimals)
			: std::nullopt;
		state->offerValid = parsed && !parsed->isZero();
		state->offer = state->offerValid ? *parsed : BigUint();
		if (!state->offerValid || !getToken || !getToken->metaKnown) {
			state->quoting = false;
			refreshQuote();
			return;
		}
		state->quoting = true;
		refreshQuote();
		state->router.quote(
			state->pay,
			state->get,
			state->offer,
			state->slippageBps,
			crl::guard(box, [=](std::vector<Quote> quotes) {
				state->quoting = false;
				state->quotes = std::move(quotes);
				refreshQuote();
			}));
	};
	state->quoteTimer.setCallback(requestQuote);
	const auto scheduleQuote = [=] {
		state->quotes.clear();
		state->quoting = true;
		const auto payToken = token(state->pay);
		const auto parsed = (payToken && payToken->metaKnown)
			? BigUint::FromAmount(
				amount->getLastText().toStdString(),
				payToken->decimals)
			: std::nullopt;
		state->offerValid = parsed && !parsed->isZero();
		refreshQuote();
		state->quoteTimer.callOnce(kQuoteDelay);
	};

	// Digits and one decimal separator only, a comma typed as a dot.
	amount->changes() | rpl::on_next([=] {
		const auto text = amount->getLastText();
		auto clean = QString();
		auto dot = false;
		for (const auto ch : text) {
			if (ch.isDigit()) {
				clean.append(ch);
			} else if ((ch == '.' || ch == ',') && !dot) {
				dot = true;
				clean.append(clean.isEmpty() ? u"0."_q : u"."_q);
			}
		}
		if (clean != text) {
			amount->setText(clean);
			amount->setCursorPosition(clean.size());
			return;
		}
		scheduleQuote();
	}, amount->lifetime());

	state->slippageChanged.events() | rpl::on_next(
		refreshQuote,
		box->lifetime());
	state->tokensChanged.events() | rpl::on_next([=] {
		refreshTokens();
		if (state->quotes.empty() && !state->quoting) {
			requestQuote();
		} else {
			refreshQuote();
		}
	}, box->lifetime());

	payCard->balance()->overrideLinkClickHandler([=] {
		const auto payToken = token(state->pay);
		if (!payToken || !payToken->balanceKnown) {
			return;
		}
		auto max = payToken->balance;
		if (IsGram(state->pay)) {
			// Keep enough for the gas the swap attaches.
			const auto reserve = BigUint(uint64_t(350'000'000));
			max = (reserve < max) ? max.sub(reserve) : BigUint();
		}
		amount->setText(QString::fromStdString(
			max.toAmount(payToken->decimals, payToken->decimals)));
	});

	const auto choose = [=](bool payingSide) {
		ShowTokenPicker(show, state, guard, [=](QString master) {
			auto &mine = payingSide ? state->pay : state->get;
			auto &other = payingSide ? state->get : state->pay;
			if (master == other) {
				std::swap(state->pay, state->get);
			} else {
				mine = master;
			}
			LoadToken(session, state, master, guard);
			refreshTokens();
			scheduleQuote();
		});
	};
	payCard->chip()->setClickedCallback([=] { choose(true); });
	getCard->chip()->setClickedCallback([=] { choose(false); });
	flip->setClickedCallback([=] {
		if (state->get.isEmpty()) {
			return;
		}
		flip->turn();
		std::swap(state->pay, state->get);
		const auto best = state->quotes.empty()
			? std::optional<BigUint>()
			: std::make_optional(state->quotes.front().ask);
		const auto payToken = token(state->pay);
		if (best && payToken) {
			amount->setText(QString::fromStdString(
				best->toAmount(payToken->decimals, payToken->decimals)));
		}
		refreshTokens();
		scheduleQuote();
	});

	routeRow->setClickedCallback([=] {
		if (state->quotes.size() < 2) {
			return;
		}
		*routesShown = !*routesShown;
		venues->toggle(*routesShown, anim::type::normal);
		routeRow->setChevronAngle(*routesShown ? 90. : 0.);
	});

	const auto showSlippageMenu = [=](not_null<QWidget*> parent) {
		state->menu = base::make_unique_q<Ui::PopupMenu>(
			parent,
			st::defaultPopupMenu);
		for (const auto bps : { 50, 100, 300, 500 }) {
			const auto text = QString::number(bps / 100.) + '%';
			state->menu->addAction(
				(bps == state->slippageBps)
					? (text + u"  \xe2\x9c\x93"_q)
					: text,
				[=] {
					state->slippageBps = bps;
					state->slippageChanged.fire({});
				});
		}
		state->menu->popup(QCursor::pos());
	};
	slipRow->setClickedCallback([=] { showSlippageMenu(slipRow); });

	box->addTopButton(st::boxTitleClose, [=] { box->closeBox(); });
	const auto more = box->addTopButton(st::boxTitleMenu, nullptr);
	more->setClickedCallback([=] {
		state->menu = base::make_unique_q<Ui::PopupMenu>(
			more,
			st::defaultPopupMenu);
		state->menu->addAction(
			L(tr::lng_gram_swap_slippage(tr::now), "Проскальзывание"),
			[=] {
				crl::on_main(box, [=] { showSlippageMenu(more); });
			},
			&st::menuIconSettings);
		state->menu->addAction(
			L(tr::lng_gram_swap_refresh(tr::now), "Обновить курс"),
			[=] { requestQuote(); },
			&st::menuIconRestore);
		state->menu->popup(QCursor::pos());
	});

	submit->setClickedCallback([=] {
		if (state->building
			|| state->quoting
			|| state->quotes.empty()
			|| session->wallet().presenceCurrent() != Presence::Ready) {
			if (session->wallet().presenceCurrent() != Presence::Ready) {
				show->showToast(tr::lng_gram_swap_not_ready(tr::now));
			}
			return;
		}
		const auto payToken = token(state->pay);
		if (payToken
			&& payToken->balanceKnown
			&& payToken->balance < state->offer) {
			return;
		}
		const auto quote = state->quotes.front();
		state->building = true;
		refreshQuote();
		state->router.build(
			state->pay,
			state->get,
			quote,
			state->slippageBps,
			crl::guard(box, [=](Swap::BuiltSwap built) {
				state->building = false;
				refreshQuote();
				const auto weak = QPointer<Ui::GenericBox>(box.get());
				ShowSwapConfirm(show, built, quote.venue, [=] {
					if (weak) {
						weak->closeBox();
					}
				});
			}),
			crl::guard(box, [=](QString) {
				state->building = false;
				refreshQuote();
				show->showToast(tr::lng_gram_swap_failed(tr::now));
			}));
	});

	refreshTokens();
	refreshQuote();
	box->setFocusCallback([=] { amount->setFocusFast(); });
}

} // namespace

void ShowSwapBox(
		std::shared_ptr<Main::SessionShow> show,
		const QString &pay,
		const QString &get) {
	show->showBox(Box(SwapBox, show, pay, get));
}

namespace Tokens {

void OpenSwap(
		not_null<Window::SessionController*> controller,
		const QString &payMaster,
		const QString &getMaster) {
	ShowSwapBox(TonConnectBoxShow(controller), payMaster, getMaster);
}

} // namespace Tokens
} // namespace Wallet
