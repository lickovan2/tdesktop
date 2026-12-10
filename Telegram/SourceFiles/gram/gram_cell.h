/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// Gram fork: a small TON cell toolkit (builder, BOC writer / reader,
// addresses, big unsigned integers). Plain standard C++ on purpose, so the
// payload code built on it can be checked against the JS SDKs outside the
// client build.

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Gram::CellKit {

using Bytes = std::vector<uint8_t>;

struct Address {
	int8_t workchain = 0;
	std::array<uint8_t, 32> hash = {};

	friend bool operator==(const Address &, const Address &) = default;
};

// User-friendly (base64 / base64url, 48 chars) or raw "wc:hex".
[[nodiscard]] std::optional<Address> ParseAddress(std::string_view text);
[[nodiscard]] std::string FormatAddress(
	const Address &address,
	bool bounceable = true,
	bool urlSafe = true,
	bool testOnly = false);

class BigUint final {
public:
	BigUint() = default;
	explicit BigUint(uint64_t value);

	[[nodiscard]] static std::optional<BigUint> FromDecimal(
		std::string_view text);
	// "0x..." or plain hex, as toncenter v3 returns stack numbers.
	[[nodiscard]] static std::optional<BigUint> FromHex(std::string_view text);
	// "12.5" with 9 decimals -> 12500000000; extra digits are rejected.
	[[nodiscard]] static std::optional<BigUint> FromAmount(
		std::string_view text,
		int decimals);

	[[nodiscard]] std::string toDecimal() const;
	[[nodiscard]] std::string toAmount(int decimals, int maxFraction) const;
	[[nodiscard]] double toDouble() const;
	[[nodiscard]] bool isZero() const;
	[[nodiscard]] int bitLength() const;
	[[nodiscard]] const Bytes &bytes() const { return _be; } // big-endian

	[[nodiscard]] BigUint mulSmall(uint32_t value) const;
	[[nodiscard]] BigUint divSmall(uint32_t value) const;
	[[nodiscard]] BigUint add(const BigUint &other) const;
	// Saturates at zero.
	[[nodiscard]] BigUint sub(const BigUint &other) const;

	friend int Compare(const BigUint &a, const BigUint &b);
	friend bool operator<(const BigUint &a, const BigUint &b) {
		return Compare(a, b) < 0;
	}
	friend bool operator==(const BigUint &a, const BigUint &b) {
		return Compare(a, b) == 0;
	}

private:
	void normalize();

	Bytes _be;

};

struct Cell;
using CellPtr = std::shared_ptr<const Cell>;

struct Cell {
	Bytes data; // bits packed big-endian, last byte zero-padded
	int bits = 0;
	std::vector<CellPtr> refs;
};

class Builder final {
public:
	Builder &storeBit(bool bit);
	Builder &storeUint(uint64_t value, int bits);
	Builder &storeInt(int64_t value, int bits);
	Builder &storeBytes(const uint8_t *data, int count);
	Builder &storeBig(const BigUint &value, int bits);
	Builder &storeCoins(const BigUint &value);
	Builder &storeCoins(uint64_t value);
	// std::nullopt stores addr_none.
	Builder &storeAddress(const std::optional<Address> &address);
	Builder &storeRef(CellPtr cell);
	Builder &storeMaybeRef(CellPtr cell);
	Builder &storeSlice(const Cell &cell); // bits and refs of another cell

	[[nodiscard]] int bits() const { return _cell.bits; }
	[[nodiscard]] CellPtr endCell() const;

private:
	Cell _cell;

};

class Slice final {
public:
	explicit Slice(CellPtr cell);

	[[nodiscard]] std::optional<uint64_t> loadUint(int bits);
	[[nodiscard]] std::optional<BigUint> loadCoins();
	// Empty optional inside means addr_none; outer nullopt is an error.
	[[nodiscard]] std::optional<std::optional<Address>> loadAddress();
	[[nodiscard]] CellPtr loadRef();
	[[nodiscard]] int remainingBits() const;

private:
	CellPtr _cell;
	int _bit = 0;
	int _ref = 0;

};

// Generic BOC with crc32c and no index, as @ton/core writes by default.
[[nodiscard]] Bytes SerializeBoc(const CellPtr &root);
[[nodiscard]] CellPtr ParseBoc(const Bytes &boc);

[[nodiscard]] std::string Base64Encode(const Bytes &data, bool urlSafe = false);
[[nodiscard]] std::optional<Bytes> Base64Decode(std::string_view text);

[[nodiscard]] std::string BocBase64(const CellPtr &root);
[[nodiscard]] CellPtr CellFromBase64(std::string_view text);

// A cell holding just one address, as get-method slice arguments need.
[[nodiscard]] CellPtr AddressCell(const std::optional<Address> &address);
// The first address stored in a get-method result cell.
[[nodiscard]] std::optional<Address> AddressFromCell(const CellPtr &cell);

} // namespace Gram::CellKit
