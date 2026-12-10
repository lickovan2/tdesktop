/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// gram fork: hover card for jetton addresses (TonAddress entities) and
// cashtags in message texts. Price, period change, a medium chart with
// 24h / 7d / 30d ranges, market cap and Buy / Sell that open the wallet swap.

#include "ui/click_handler.h"

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace HistoryView {

// From Element::clickHandlerActiveChanged for every message text link.
// Ignores anything that is not a TonAddress / Cashtag handler.
void TokenCardLinkHover(
	not_null<Main::Session*> session,
	const ClickHandlerPtr &handler,
	bool active);

// TonAddressClickHandler: a jetton master opens the swap (buy), anything
// else falls back to `fallback` (the wallet's ordinary address handling).
void TokenCardAddressClick(
	not_null<Window::SessionController*> controller,
	const QString &address,
	Fn<void()> fallback);

// CashtagClickHandler: true when the ticker is a known jetton and the swap
// was opened, false to keep the ordinary cashtag search.
[[nodiscard]] bool TokenCardCashtagClick(
	not_null<Window::SessionController*> controller,
	const QString &tag);

} // namespace HistoryView
