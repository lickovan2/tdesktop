/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "gram/gram_cell.h"

#include <algorithm>
#include <deque>
#include <exception>

namespace Gram::CellKit {
namespace {

constexpr auto kBocMagic = uint32_t(0xB5EE9C72);
constexpr auto kMaxCellBits = 1023;
constexpr auto kMaxCellRefs = 4;

[[nodiscard]] uint16_t Crc16(const uint8_t *data, size_t size) {
	auto crc = uint32_t(0);
	for (auto i = size_t(0); i != size; ++i) {
		crc ^= uint32_t(data[i]) << 8;
		for (auto bit = 0; bit != 8; ++bit) {
			crc = (crc & 0x8000) ? ((crc << 1) ^ 0x1021) : (crc << 1);
			crc &= 0xFFFF;
		}
	}
	return uint16_t(crc);
}

[[nodiscard]] uint32_t Crc32c(const uint8_t *data, size_t size) {
	auto crc = uint32_t(0xFFFFFFFF);
	for (auto i = size_t(0); i != size; ++i) {
		crc ^= data[i];
		for (auto bit = 0; bit != 8; ++bit) {
			crc = (crc & 1) ? ((crc >> 1) ^ 0x82F63B78) : (crc >> 1);
		}
	}
	return crc ^ 0xFFFFFFFF;
}

[[nodiscard]] int HexValue(char c) {
	if (c >= '0' && c <= '9') {
		return c - '0';
	} else if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	} else if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

[[nodiscard]] int BytesFor(uint64_t value) {
	auto result = 1;
	while (value >= (uint64_t(1) << (result * 8)) && result < 8) {
		++result;
	}
	return result;
}

void WriteUintBE(Bytes &to, uint64_t value, int bytes) {
	for (auto i = bytes; i != 0; --i) {
		to.push_back(uint8_t((value >> ((i - 1) * 8)) & 0xFF));
	}
}

[[nodiscard]] bool GetBit(const Bytes &data, int index) {
	return (data[index / 8] >> (7 - (index % 8))) & 1;
}

} // namespace

std::optional<Address> ParseAddress(std::string_view text) {
	while (!text.empty() && (text.front() == ' ')) {
		text.remove_prefix(1);
	}
	while (!text.empty() && (text.back() == ' ')) {
		text.remove_suffix(1);
	}
	const auto colon = text.find(':');
	if (colon != std::string_view::npos) {
		const auto wc = text.substr(0, colon);
		const auto hex = text.substr(colon + 1);
		if (hex.size() != 64 || wc.empty() || wc.size() > 4) {
			return std::nullopt;
		}
		auto workchain = 0;
		auto negative = false;
		for (auto i = size_t(0); i != wc.size(); ++i) {
			if (i == 0 && wc[i] == '-') {
				negative = true;
			} else if (wc[i] >= '0' && wc[i] <= '9') {
				workchain = workchain * 10 + (wc[i] - '0');
			} else {
				return std::nullopt;
			}
		}
		auto result = Address{
			.workchain = int8_t(negative ? -workchain : workchain),
		};
		for (auto i = 0; i != 32; ++i) {
			const auto high = HexValue(hex[i * 2]);
			const auto low = HexValue(hex[i * 2 + 1]);
			if (high < 0 || low < 0) {
				return std::nullopt;
			}
			result.hash[i] = uint8_t(high * 16 + low);
		}
		return result;
	}
	if (text.size() != 48) {
		return std::nullopt;
	}
	const auto bytes = Base64Decode(text);
	if (!bytes || bytes->size() != 36) {
		return std::nullopt;
	}
	const auto &b = *bytes;
	const auto crc = Crc16(b.data(), 34);
	if (b[34] != uint8_t(crc >> 8) || b[35] != uint8_t(crc & 0xFF)) {
		return std::nullopt;
	}
	const auto tag = uint8_t(b[0] & 0x7F);
	if (tag != 0x11 && tag != 0x51) {
		return std::nullopt;
	}
	auto result = Address{ .workchain = int8_t(b[1]) };
	std::copy(b.begin() + 2, b.begin() + 34, result.hash.begin());
	return result;
}

std::string FormatAddress(
		const Address &address,
		bool bounceable,
		bool urlSafe,
		bool testOnly) {
	auto bytes = Bytes();
	bytes.reserve(36);
	bytes.push_back(uint8_t((bounceable ? 0x11 : 0x51) | (testOnly ? 0x80 : 0)));
	bytes.push_back(uint8_t(address.workchain));
	bytes.insert(end(bytes), address.hash.begin(), address.hash.end());
	const auto crc = Crc16(bytes.data(), bytes.size());
	bytes.push_back(uint8_t(crc >> 8));
	bytes.push_back(uint8_t(crc & 0xFF));
	return Base64Encode(bytes, urlSafe);
}

BigUint::BigUint(uint64_t value) {
	while (value) {
		_be.insert(_be.begin(), uint8_t(value & 0xFF));
		value >>= 8;
	}
}

void BigUint::normalize() {
	auto i = _be.begin();
	while (i != _be.end() && *i == 0) {
		++i;
	}
	_be.erase(_be.begin(), i);
}

std::optional<BigUint> BigUint::FromDecimal(std::string_view text) {
	if (text.empty() || text.size() > 80) {
		return std::nullopt;
	}
	auto result = BigUint();
	for (const auto c : text) {
		if (c < '0' || c > '9') {
			return std::nullopt;
		}
		result = result.mulSmall(10).add(BigUint(uint64_t(c - '0')));
	}
	return result;
}

std::optional<BigUint> BigUint::FromHex(std::string_view text) {
	auto negative = false;
	if (!text.empty() && text.front() == '-') {
		negative = true;
		text.remove_prefix(1);
	}
	if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
		text.remove_prefix(2);
	}
	if (negative || text.empty() || text.size() > 80) {
		return std::nullopt;
	}
	auto result = BigUint();
	for (const auto c : text) {
		const auto value = HexValue(c);
		if (value < 0) {
			return std::nullopt;
		}
		result = result.mulSmall(16).add(BigUint(uint64_t(value)));
	}
	return result;
}

std::optional<BigUint> BigUint::FromAmount(
		std::string_view text,
		int decimals) {
	auto integer = std::string();
	auto fraction = std::string();
	auto dot = false;
	for (const auto c : text) {
		if (c == '.' || c == ',') {
			if (dot) {
				return std::nullopt;
			}
			dot = true;
		} else if (c >= '0' && c <= '9') {
			(dot ? fraction : integer).push_back(c);
		} else if (c != ' ' && c != '\'' && c != '_') {
			return std::nullopt;
		}
	}
	while (!fraction.empty() && fraction.back() == '0') {
		fraction.pop_back();
	}
	if (int(fraction.size()) > decimals) {
		return std::nullopt;
	}
	if (integer.empty() && fraction.empty()) {
		return std::nullopt;
	}
	fraction.append(size_t(decimals - int(fraction.size())), '0');
	auto digits = integer + fraction;
	auto start = digits.find_first_not_of('0');
	if (start == std::string::npos) {
		return BigUint();
	}
	return FromDecimal(std::string_view(digits).substr(start));
}

std::string BigUint::toDecimal() const {
	if (isZero()) {
		return "0";
	}
	auto digits = std::string();
	auto current = *this;
	while (!current.isZero()) {
		auto remainder = uint32_t(0);
		auto next = Bytes();
		next.reserve(current._be.size());
		for (const auto byte : current._be) {
			const auto value = (remainder << 8) | byte;
			next.push_back(uint8_t(value / 10));
			remainder = value % 10;
		}
		current._be = std::move(next);
		current.normalize();
		digits.push_back(char('0' + remainder));
	}
	std::reverse(digits.begin(), digits.end());
	return digits;
}

std::string BigUint::toAmount(int decimals, int maxFraction) const {
	auto digits = toDecimal();
	if (int(digits.size()) <= decimals) {
		digits.insert(0, size_t(decimals + 1 - int(digits.size())), '0');
	}
	auto integer = digits.substr(0, digits.size() - decimals);
	auto fraction = digits.substr(digits.size() - decimals);
	if (int(fraction.size()) > maxFraction) {
		fraction.resize(std::max(maxFraction, 0));
	}
	while (!fraction.empty() && fraction.back() == '0') {
		fraction.pop_back();
	}
	return fraction.empty() ? integer : (integer + '.' + fraction);
}

double BigUint::toDouble() const {
	auto result = 0.;
	for (const auto byte : _be) {
		result = result * 256. + byte;
	}
	return result;
}

bool BigUint::isZero() const {
	return _be.empty();
}

int BigUint::bitLength() const {
	if (_be.empty()) {
		return 0;
	}
	auto top = _be.front();
	auto bits = 0;
	while (top) {
		++bits;
		top >>= 1;
	}
	return int(_be.size() - 1) * 8 + bits;
}

BigUint BigUint::mulSmall(uint32_t value) const {
	auto result = BigUint();
	result._be.resize(_be.size() + 4);
	auto carry = uint64_t(0);
	for (auto i = int(_be.size()) - 1, j = int(result._be.size()) - 1;
			j >= 0;
			--i, --j) {
		const auto current = (i >= 0 ? uint64_t(_be[i]) : 0) * value + carry;
		result._be[j] = uint8_t(current & 0xFF);
		carry = current >> 8;
	}
	result.normalize();
	return result;
}

BigUint BigUint::divSmall(uint32_t value) const {
	auto result = BigUint();
	result._be.reserve(_be.size());
	auto remainder = uint64_t(0);
	for (const auto byte : _be) {
		const auto current = (remainder << 8) | byte;
		result._be.push_back(uint8_t(current / value));
		remainder = current % value;
	}
	result.normalize();
	return result;
}

BigUint BigUint::add(const BigUint &other) const {
	auto result = BigUint();
	const auto size = std::max(_be.size(), other._be.size()) + 1;
	result._be.resize(size);
	auto carry = 0;
	for (auto k = 0; k != int(size); ++k) {
		const auto a = (k < int(_be.size())) ? _be[_be.size() - 1 - k] : 0;
		const auto b = (k < int(other._be.size()))
			? other._be[other._be.size() - 1 - k]
			: 0;
		const auto sum = a + b + carry;
		result._be[size - 1 - k] = uint8_t(sum & 0xFF);
		carry = sum >> 8;
	}
	result.normalize();
	return result;
}

BigUint BigUint::sub(const BigUint &other) const {
	if (Compare(*this, other) <= 0) {
		return BigUint();
	}
	auto result = *this;
	auto borrow = 0;
	for (auto k = 0; k != int(result._be.size()); ++k) {
		const auto index = result._be.size() - 1 - k;
		const auto b = (k < int(other._be.size()))
			? other._be[other._be.size() - 1 - k]
			: 0;
		auto value = int(result._be[index]) - b - borrow;
		borrow = (value < 0) ? 1 : 0;
		if (value < 0) {
			value += 256;
		}
		result._be[index] = uint8_t(value);
	}
	result.normalize();
	return result;
}

int Compare(const BigUint &a, const BigUint &b) {
	if (a._be.size() != b._be.size()) {
		return (a._be.size() < b._be.size()) ? -1 : 1;
	}
	for (auto i = size_t(0); i != a._be.size(); ++i) {
		if (a._be[i] != b._be[i]) {
			return (a._be[i] < b._be[i]) ? -1 : 1;
		}
	}
	return 0;
}

Builder &Builder::storeBit(bool bit) {
	if (_cell.bits >= kMaxCellBits) {
		throw std::exception();
	}
	if (_cell.bits % 8 == 0) {
		_cell.data.push_back(0);
	}
	if (bit) {
		_cell.data.back() |= uint8_t(1 << (7 - (_cell.bits % 8)));
	}
	++_cell.bits;
	return *this;
}

Builder &Builder::storeUint(uint64_t value, int bits) {
	for (auto i = bits; i != 0; --i) {
		storeBit((i - 1 < 64) ? ((value >> (i - 1)) & 1) : false);
	}
	return *this;
}

Builder &Builder::storeInt(int64_t value, int bits) {
	return storeUint(uint64_t(value), bits);
}

Builder &Builder::storeBytes(const uint8_t *data, int count) {
	for (auto i = 0; i != count; ++i) {
		storeUint(data[i], 8);
	}
	return *this;
}

Builder &Builder::storeBig(const BigUint &value, int bits) {
	const auto &be = value.bytes();
	const auto total = int(be.size()) * 8;
	for (auto i = bits - 1; i >= 0; --i) {
		auto bit = false;
		if (i < total) {
			const auto byte = be[be.size() - 1 - (i / 8)];
			bit = (byte >> (i % 8)) & 1;
		}
		storeBit(bit);
	}
	return *this;
}

Builder &Builder::storeCoins(const BigUint &value) {
	const auto bytes = int(value.bytes().size());
	storeUint(uint64_t(bytes), 4);
	return storeBig(value, bytes * 8);
}

Builder &Builder::storeCoins(uint64_t value) {
	return storeCoins(BigUint(value));
}

Builder &Builder::storeAddress(const std::optional<Address> &address) {
	if (!address) {
		return storeUint(0, 2);
	}
	storeUint(0b10, 2);
	storeBit(false);
	storeInt(address->workchain, 8);
	return storeBytes(address->hash.data(), 32);
}

Builder &Builder::storeRef(CellPtr cell) {
	if (!cell || int(_cell.refs.size()) >= kMaxCellRefs) {
		throw std::exception();
	}
	_cell.refs.push_back(std::move(cell));
	return *this;
}

Builder &Builder::storeMaybeRef(CellPtr cell) {
	if (!cell) {
		return storeBit(false);
	}
	storeBit(true);
	return storeRef(std::move(cell));
}

Builder &Builder::storeSlice(const Cell &cell) {
	for (auto i = 0; i != cell.bits; ++i) {
		storeBit(GetBit(cell.data, i));
	}
	for (const auto &ref : cell.refs) {
		storeRef(ref);
	}
	return *this;
}

CellPtr Builder::endCell() const {
	return std::make_shared<const Cell>(_cell);
}

Slice::Slice(CellPtr cell) : _cell(std::move(cell)) {
}

std::optional<uint64_t> Slice::loadUint(int bits) {
	if (!_cell || bits > 64 || _bit + bits > _cell->bits) {
		return std::nullopt;
	}
	auto result = uint64_t(0);
	for (auto i = 0; i != bits; ++i) {
		result = (result << 1) | (GetBit(_cell->data, _bit++) ? 1 : 0);
	}
	return result;
}

std::optional<BigUint> Slice::loadCoins() {
	const auto size = loadUint(4);
	if (!size) {
		return std::nullopt;
	}
	auto result = BigUint();
	for (auto i = 0; i != int(*size); ++i) {
		const auto byte = loadUint(8);
		if (!byte) {
			return std::nullopt;
		}
		result = result.mulSmall(256).add(BigUint(*byte));
	}
	return result;
}

std::optional<std::optional<Address>> Slice::loadAddress() {
	const auto tag = loadUint(2);
	if (!tag) {
		return std::nullopt;
	} else if (*tag == 0) {
		return std::optional<Address>();
	} else if (*tag != 0b10) {
		return std::nullopt;
	}
	const auto anycast = loadUint(1);
	const auto wc = loadUint(8);
	if (!anycast || *anycast || !wc) {
		return std::nullopt;
	}
	auto result = Address{ .workchain = int8_t(uint8_t(*wc)) };
	for (auto i = 0; i != 32; ++i) {
		const auto byte = loadUint(8);
		if (!byte) {
			return std::nullopt;
		}
		result.hash[i] = uint8_t(*byte);
	}
	return std::optional<Address>(result);
}

CellPtr Slice::loadRef() {
	if (!_cell || _ref >= int(_cell->refs.size())) {
		return nullptr;
	}
	return _cell->refs[_ref++];
}

int Slice::remainingBits() const {
	return _cell ? (_cell->bits - _bit) : 0;
}

Bytes SerializeBoc(const CellPtr &root) {
	auto order = std::vector<const Cell*>();
	auto queue = std::deque<const Cell*>{ root.get() };
	while (!queue.empty()) {
		const auto cell = queue.front();
		queue.pop_front();
		order.push_back(cell);
		for (const auto &ref : cell->refs) {
			queue.push_back(ref.get());
		}
	}
	// BFS over a tree hands out indexes in queue order, so a cell's refs are
	// the consecutive indexes after everything queued before them.
	auto refIndex = std::vector<std::vector<int>>(order.size());
	auto next = 1;
	for (auto i = 0; i != int(order.size()); ++i) {
		for (auto j = 0; j != int(order[i]->refs.size()); ++j) {
			refIndex[i].push_back(next++);
		}
	}
	const auto sizeBytes = BytesFor(order.size());
	auto cells = Bytes();
	for (auto i = 0; i != int(order.size()); ++i) {
		const auto cell = order[i];
		const auto full = cell->bits / 8;
		const auto ceil = (cell->bits + 7) / 8;
		cells.push_back(uint8_t(cell->refs.size()));
		cells.push_back(uint8_t(full + ceil));
		auto data = cell->data;
		data.resize(ceil);
		if (cell->bits % 8) {
			data.back() |= uint8_t(1 << (7 - (cell->bits % 8)));
		}
		cells.insert(end(cells), data.begin(), data.end());
		for (const auto index : refIndex[i]) {
			WriteUintBE(cells, uint64_t(index), sizeBytes);
		}
	}
	const auto offBytes = BytesFor(cells.size());
	auto result = Bytes();
	WriteUintBE(result, kBocMagic, 4);
	result.push_back(uint8_t((1 << 6) | sizeBytes));
	result.push_back(uint8_t(offBytes));
	WriteUintBE(result, order.size(), sizeBytes);
	WriteUintBE(result, 1, sizeBytes);
	WriteUintBE(result, 0, sizeBytes);
	WriteUintBE(result, cells.size(), offBytes);
	WriteUintBE(result, 0, sizeBytes);
	result.insert(end(result), cells.begin(), cells.end());
	const auto crc = Crc32c(result.data(), result.size());
	for (auto i = 0; i != 4; ++i) {
		result.push_back(uint8_t((crc >> (i * 8)) & 0xFF));
	}
	return result;
}

CellPtr ParseBoc(const Bytes &boc) {
	auto offset = size_t(0);
	const auto read = [&](int bytes) -> std::optional<uint64_t> {
		if (bytes < 0 || bytes > 8 || offset + bytes > boc.size()) {
			return std::nullopt;
		}
		auto result = uint64_t(0);
		for (auto i = 0; i != bytes; ++i) {
			result = (result << 8) | boc[offset++];
		}
		return result;
	};
	const auto magic = read(4);
	const auto flags = read(1);
	const auto offBytes = read(1);
	if (!magic || *magic != kBocMagic || !flags || !offBytes) {
		return nullptr;
	}
	const auto hasIndex = (*flags & 0x80) != 0;
	const auto sizeBytes = int(*flags & 0x07);
	const auto count = read(sizeBytes);
	const auto roots = read(sizeBytes);
	const auto absent = read(sizeBytes);
	const auto total = read(int(*offBytes));
	if (!count || !roots || !absent || !total || *roots < 1 || *count > 4096) {
		return nullptr;
	}
	const auto rootIndex = read(sizeBytes);
	for (auto i = uint64_t(1); i < *roots; ++i) {
		if (!read(sizeBytes)) {
			return nullptr;
		}
	}
	if (!rootIndex) {
		return nullptr;
	}
	if (hasIndex) {
		offset += size_t(*count) * size_t(*offBytes);
	}
	struct Raw {
		Bytes data;
		int bits = 0;
		std::vector<uint64_t> refs;
	};
	auto raws = std::vector<Raw>(*count);
	for (auto &raw : raws) {
		const auto d1 = read(1);
		const auto d2 = read(1);
		if (!d1 || !d2 || (*d1 & 0x08)) {
			return nullptr; // exotic cells are not expected here
		}
		const auto refs = int(*d1 & 0x07);
		const auto ceil = int((*d2 + 1) / 2);
		const auto full = (*d2 % 2) == 0;
		if (offset + ceil > boc.size()) {
			return nullptr;
		}
		raw.data.assign(boc.begin() + offset, boc.begin() + offset + ceil);
		offset += ceil;
		raw.bits = ceil * 8;
		if (!full && ceil > 0) {
			auto last = raw.data.back();
			auto trailing = 0;
			while (trailing < 8 && !(last & 1)) {
				last >>= 1;
				++trailing;
			}
			raw.bits = ceil * 8 - trailing - 1;
			raw.data.back() &= uint8_t(0xFF << (trailing + 1));
		}
		for (auto j = 0; j != refs; ++j) {
			const auto index = read(sizeBytes);
			if (!index || *index >= *count) {
				return nullptr;
			}
			raw.refs.push_back(*index);
		}
	}
	auto built = std::vector<CellPtr>(*count);
	for (auto i = int(*count) - 1; i >= 0; --i) {
		auto cell = Cell{ .data = raws[i].data, .bits = raws[i].bits };
		for (const auto index : raws[i].refs) {
			if (index <= uint64_t(i) || !built[index]) {
				return nullptr;
			}
			cell.refs.push_back(built[index]);
		}
		built[i] = std::make_shared<const Cell>(std::move(cell));
	}
	return (*rootIndex < *count) ? built[*rootIndex] : nullptr;
}

std::string Base64Encode(const Bytes &data, bool urlSafe) {
	const auto alphabet = urlSafe
		? "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
		: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	auto result = std::string();
	auto i = size_t(0);
	for (; i + 2 < data.size(); i += 3) {
		const auto v = (uint32_t(data[i]) << 16)
			| (uint32_t(data[i + 1]) << 8)
			| data[i + 2];
		result.push_back(alphabet[(v >> 18) & 63]);
		result.push_back(alphabet[(v >> 12) & 63]);
		result.push_back(alphabet[(v >> 6) & 63]);
		result.push_back(alphabet[v & 63]);
	}
	if (i + 1 == data.size()) {
		const auto v = uint32_t(data[i]) << 16;
		result.push_back(alphabet[(v >> 18) & 63]);
		result.push_back(alphabet[(v >> 12) & 63]);
		result.append("==");
	} else if (i + 2 == data.size()) {
		const auto v = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8);
		result.push_back(alphabet[(v >> 18) & 63]);
		result.push_back(alphabet[(v >> 12) & 63]);
		result.push_back(alphabet[(v >> 6) & 63]);
		result.push_back('=');
	}
	return result;
}

std::optional<Bytes> Base64Decode(std::string_view text) {
	auto result = Bytes();
	auto buffer = uint32_t(0);
	auto bits = 0;
	for (const auto c : text) {
		auto value = -1;
		if (c >= 'A' && c <= 'Z') {
			value = c - 'A';
		} else if (c >= 'a' && c <= 'z') {
			value = c - 'a' + 26;
		} else if (c >= '0' && c <= '9') {
			value = c - '0' + 52;
		} else if (c == '+' || c == '-') {
			value = 62;
		} else if (c == '/' || c == '_') {
			value = 63;
		} else if (c == '=') {
			break;
		} else if (c == '\n' || c == '\r' || c == ' ') {
			continue;
		} else {
			return std::nullopt;
		}
		buffer = (buffer << 6) | uint32_t(value);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			result.push_back(uint8_t((buffer >> bits) & 0xFF));
		}
	}
	return result;
}

std::string BocBase64(const CellPtr &root) {
	return Base64Encode(SerializeBoc(root));
}

CellPtr CellFromBase64(std::string_view text) {
	const auto bytes = Base64Decode(text);
	return bytes ? ParseBoc(*bytes) : nullptr;
}

CellPtr AddressCell(const std::optional<Address> &address) {
	return Builder().storeAddress(address).endCell();
}

std::optional<Address> AddressFromCell(const CellPtr &cell) {
	auto slice = Slice(cell);
	const auto loaded = slice.loadAddress();
	return loaded ? *loaded : std::nullopt;
}

} // namespace Gram::CellKit
