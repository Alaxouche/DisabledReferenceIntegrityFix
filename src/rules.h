#pragma once

// Rules that depend only on names and numbers. No engine headers here, so they
// can be tested without the game.

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace DisabledReferenceIntegrityFix::Rules
{
	inline std::string ToLower(std::string_view a_text)
	{
		std::string out(a_text);
		for (auto& c : out)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return out;
	}

	inline std::optional<bool> ParseBool(std::string_view a_text)
	{
		const auto text = ToLower(a_text);
		for (const std::string_view yes : { "true", "1", "yes", "on", "t", "y" })
			if (text == yes) return true;
		for (const std::string_view no : { "false", "0", "no", "off", "f", "n" })
			if (text == no) return false;
		return std::nullopt;
	}

	// FormIDs are always hexadecimal, with or without "0x": xEdit and the console
	// show "0003F4BE", which a base-detecting parser would read as octal.
	inline std::optional<std::uint32_t> ParseFormID(std::string_view a_text)
	{
		if (a_text.starts_with("0x") || a_text.starts_with("0X")) a_text.remove_prefix(2);
		if (a_text.empty() || a_text.size() > 8) return std::nullopt;

		std::uint32_t id = 0;
		const auto*   end = a_text.data() + a_text.size();
		const auto    result = std::from_chars(a_text.data(), end, id, 16);
		if (result.ec != std::errc{} || result.ptr != end) return std::nullopt;
		return id;
	}

	// Output of Synthesis or of a Z-Floor patcher. Such a file copies records to
	// clamp or forward them, so its override never means "a mod hid this".
	inline bool IsGeneratedPatch(std::string_view a_fileName)
	{
		const auto name = ToLower(a_fileName);
		if (name.starts_with("synthesis")) return true;
		for (const std::string_view token : { "zfloor", "z-floor", "z_floor", "z floor" }) {
			if (name.find(token) != std::string::npos) return true;
		}
		return false;
	}

	// Compares the part of a FormID that does not depend on the load order. The
	// loaded form tells how many digits that is.
	inline bool IsSameLocalID(std::uint32_t a_formID, std::uint32_t a_configuredID)
	{
		const auto mask = (a_formID >> 24) == 0xFE ? 0x00000FFFu : 0x00FFFFFFu;
		return ((a_formID ^ a_configuredID) & mask) == 0;
	}

	inline constexpr float kFloor            = -30000.0f;
	inline constexpr float kParkingTolerance = 1.0f;

	// Interiors have no world floor, so only the exact parking height counts. If a
	// generated patch overrides the record that height may be a clamp of real,
	// deeper geometry, and the original height is unknown: leave it alone.
	inline bool IsBelowFloor(float a_z, bool a_interior, bool a_generatedOverride)
	{
		if (!a_interior) return a_z <= kFloor;
		return !a_generatedOverride && std::fabs(a_z - kFloor) <= kParkingTolerance;
	}
}
