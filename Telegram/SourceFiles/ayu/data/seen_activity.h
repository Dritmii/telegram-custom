// Last noticed activity of people who hide their last seen time.
// tdata/activity.json is written by the server archive: {"user id": unixtime}.
#pragma once

namespace AyuActivity {

// Empty if nothing is known.
[[nodiscard]] QString Text(uint64 userId, TimeId now);

} // namespace AyuActivity
