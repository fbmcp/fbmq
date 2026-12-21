// Author: Ioannis Brant-Ioannidis

// Reading a row's time.

#ifndef FBMQ_SRC_CORE_TIME_H_
#define FBMQ_SRC_CORE_TIME_H_

#include <cstdint>
#include <string_view>

#include "fbmq/fbmq.h"

namespace fbmq::internal {

// "2026-11-29", "2026-11-29 10:00:01", "2026-11-29T10:00:01.123456Z",
// "2026-11-29T10:00:01+02:00" and the like. A time without a zone is
// `offset_minutes` east of UTC. Text that holds only digits (and a sign) is
// a number of `unit` since 1970. False when the text is none of these.
bool ParseTimeText(std::string_view text, int offset_minutes, TimeUnit unit,
                   int64_t* ns, uint16_t* flags);

// A time the database holds as a value rather than text: `secs` since
// 1970 plus `frac_ns`, from 0 to 999,999,999. A time without a zone is
// `offset_minutes` east of UTC, as in ParseTimeText; the result is the same
// as parsing the time's text. False when it is out of range.
bool WallTimeToNs(int64_t secs, int64_t frac_ns, bool has_zone,
                  int offset_minutes, int64_t* ns, uint16_t* flags);

// A number of `unit` since 1970, in ns. False on overflow.
bool EpochToNs(int64_t value, TimeUnit unit, int64_t* ns);
// Seconds (or another unit) with a fraction. False when out of range.
bool EpochToNs(double value, TimeUnit unit, int64_t* ns);

}  // namespace fbmq::internal

#endif  // FBMQ_SRC_CORE_TIME_H_
