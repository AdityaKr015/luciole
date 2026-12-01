#include "browser/file_groups.h"
#include "test_check.h"
#include "ui/controls/virtual_grid_layout.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <glib.h>
#include <limits>
#include <memory>
#include <print>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
  using luciole::DateGroup;
  using luciole::DateGroups;
  using DateTime = std::unique_ptr<GDateTime, decltype(&g_date_time_unref)>;

  std::uint64_t local(int year, int month, int day, int hour = 0, int minute = 0) {
    const DateTime date(g_date_time_new_local(year, month, day, hour, minute, 0), g_date_time_unref);
    TEST_CHECK(date != nullptr);
    return static_cast<std::uint64_t>(g_date_time_to_unix(date.get()));
  }

  void testCalendarGroups() {
    g_setenv("TZ", "UTC", true);
    const DateGroups groups(static_cast<std::int64_t>(local(2026, 11, 18, 12)));
    TEST_CHECK(groups.day() == static_cast<std::int64_t>(local(2026, 11, 18)));
    for (const auto& [time, expected] : std::array{
             std::pair{local(2026, 11, 19), DateGroup::Future},
             std::pair{local(2026, 11, 18, 23, 59), DateGroup::Today}, std::pair{local(2026, 11, 18), DateGroup::Today},
             std::pair{local(2026, 11, 17, 23, 59), DateGroup::Yesterday},
             std::pair{local(2026, 11, 17), DateGroup::Yesterday}, std::pair{local(2026, 11, 16), DateGroup::ThisWeek},
             std::pair{local(2026, 11, 15, 23, 59), DateGroup::LastWeek},
             std::pair{local(2026, 11, 9), DateGroup::LastWeek},
             std::pair{local(2026, 11, 8, 23, 59), DateGroup::ThisMonth},
             std::pair{local(2026, 11, 1), DateGroup::ThisMonth},
             std::pair{local(2026, 10, 31, 23, 59), DateGroup::LastMonth},
             std::pair{local(2026, 10, 1), DateGroup::LastMonth},
             std::pair{local(2026, 9, 30, 23, 59), DateGroup::Older}
         }) {
      TEST_CHECK(groups.group(time) == expected);
      TEST_CHECK(!DateGroups::labelKey(expected).empty());
    }
    TEST_CHECK(groups.group(std::nullopt) == DateGroup::Unknown);
    TEST_CHECK(groups.group(0) == DateGroup::Older);
    TEST_CHECK(groups.group(std::numeric_limits<std::uint64_t>::max()) == DateGroup::Unknown);
    const DateGroups newYear(static_cast<std::int64_t>(local(2027, 1, 1, 12)));
    TEST_CHECK(newYear.group(local(2026, 12, 31)) == DateGroup::Yesterday);
    TEST_CHECK(newYear.group(local(2026, 12, 1)) == DateGroup::LastMonth);
    const DateGroups leap(static_cast<std::int64_t>(local(2024, 3, 1, 12)));
    TEST_CHECK(leap.group(local(2024, 2, 29, 23, 59)) == DateGroup::Yesterday);
    TEST_CHECK(leap.group(local(2024, 2, 1)) == DateGroup::LastMonth);
  }

  void testLocalDaylightSaving() {
    g_setenv("TZ", "Europe/Berlin", true);
    // Calendar arithmetic keeps local boundaries across both 23-hour and 25-hour days.
    for (const auto& [month, day] : std::array{std::pair{3, 29}, std::pair{10, 25}}) {
      const auto midnight = local(2026, month, day);
      const auto tomorrow = local(2026, month, day + 1);
      TEST_CHECK(tomorrow - midnight == (month == 3 ? 23U : 25U) * 3600U);
      const DateGroups current(static_cast<std::int64_t>(local(2026, month, day, 12)));
      TEST_CHECK(current.group(midnight) == DateGroup::Today);
      TEST_CHECK(current.group(tomorrow - 1) == DateGroup::Today);
      TEST_CHECK(current.group(tomorrow) == DateGroup::Future);
      const DateGroups following(static_cast<std::int64_t>(tomorrow));
      TEST_CHECK(following.group(midnight) == DateGroup::Yesterday);
      TEST_CHECK(following.group(midnight - 1) == DateGroup::LastWeek);
    }
  }

  void testSectionGeometry() {
    VirtualGridLayout layout;
    const std::array starts{0UZ, 5UZ, 7UZ};
    layout.reset(11, 3, 40, 4, starts, 24);
    TEST_CHECK(layout.grouped() && layout.rowCount() == 5 && layout.height() == 288);
    TEST_CHECK(layout.sections().size() == 3);
    TEST_CHECK(layout.rowTop(0) == 24 && layout.rowTop(1) == 68);
    TEST_CHECK(layout.rowTop(2) == 136 && layout.rowTop(3) == 204 && layout.rowTop(4) == 248);
    TEST_CHECK(layout.rowForIndex(5) == 2 && layout.columnForIndex(5) == 0);
    TEST_CHECK(layout.rowForIndex(7) == 3 && layout.columnForIndex(7) == 0);
    TEST_CHECK(!layout.indexAt(1, 2) && !layout.indexAt(2, 2));
    TEST_CHECK(layout.indexAt(3, 2) == 9 && layout.indexAt(4, 0) == 10);
    TEST_CHECK(!layout.indexAt(4, 1) && !layout.indexAt(5, 0));
    TEST_CHECK(layout.rowAt(0) == 0 && layout.rowAt(23) == 0);
    TEST_CHECK(layout.rowAt(112) == 2 && layout.rowAt(135) == 2);
    TEST_CHECK(layout.rowAt(180) == 3 && layout.rowAt(203) == 3);
    TEST_CHECK(layout.rowAt(1e6F) == 4 && layout.rowAt(-100) == 0);

    // Changing the number of columns starts each section on a fresh row and retains every real item index.
    for (std::size_t count = 1; count <= 60; ++count) {
      std::vector<std::size_t> sections;
      for (std::size_t index = 0; index < count; index += 5) {
        sections.push_back(index);
      }
      for (std::size_t columns = 1; columns <= 8; ++columns) {
        layout.reset(count, columns, 40, 4, sections, 24);
        std::size_t visited = 0;
        for (std::size_t row = 0; row < layout.rowCount(); ++row) {
          TEST_CHECK(layout.rowAt(layout.rowTop(row) + 20) == row);
          for (std::size_t column = 0; column < columns; ++column) {
            if (const auto index = layout.indexAt(row, column)) {
              TEST_CHECK(*index == visited++);
              TEST_CHECK(layout.rowForIndex(*index) == row && layout.columnForIndex(*index) == column);
            }
          }
        }
        TEST_CHECK(visited == count);
        TEST_CHECK(layout.height() == layout.rowTop(layout.rowCount() - 1) + 40);
        layout.reset(count, columns, 40, 4);
        TEST_CHECK(!layout.grouped());
        TEST_CHECK(layout.rowCount() == (count + columns - 1) / columns);
        for (std::size_t index = 0; index < count; ++index) {
          TEST_CHECK(layout.rowForIndex(index) == index / columns && layout.columnForIndex(index) == index % columns);
        }
      }
    }
    layout.reset(0, 3, 40, 4);
    TEST_CHECK(layout.height() == 0 && layout.rowCount() == 0 && !layout.indexAt(0, 0));
    layout.reset(1, 1, 0, 0);
    TEST_CHECK(layout.rowAt(100) == 0);
    for (const auto& invalid : std::vector<std::vector<std::size_t>>{{1}, {0, 0}, {0, 5}, {0, 4, 3}}) {
      bool rejected = false;
      try {
        layout.reset(5, 3, 40, 4, invalid, 24);
      } catch (const std::invalid_argument&) {
        rejected = true;
      }
      TEST_CHECK(rejected);
    }
  }
} // namespace

int main() {
  try {
    const char* original = std::getenv("TZ");
    const std::optional<std::string> saved = original ? std::optional(std::string(original)) : std::nullopt;
    testCalendarGroups();
    testLocalDaylightSaving();
    if (saved) {
      g_setenv("TZ", saved->c_str(), true);
    } else {
      g_unsetenv("TZ");
    }
    testSectionGeometry();
    std::println("file grouping checks passed");
    return 0;
  } catch (const std::exception& error) {
    std::println(stderr, "file grouping test: {}", error.what());
    return 1;
  }
}
