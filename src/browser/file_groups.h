#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace luciole {
  enum class DateGroup : std::uint8_t {
    Future,
    Today,
    Yesterday,
    ThisWeek,
    LastWeek,
    ThisMonth,
    LastMonth,
    Older,
    Unknown
  };

  // Calendar boundaries in the local timezone. Weeks begin on Monday; midnight and month arithmetic preserve DST.
  class DateGroups {
  public:
    explicit DateGroups(std::int64_t now);
    DateGroup group(std::optional<std::uint64_t> seconds) const;
    std::int64_t day() const { return m_boundaries[1]; }
    static std::string_view labelKey(DateGroup group);

  private:
    std::array<std::int64_t, 7> m_boundaries{};
  };
} // namespace luciole
