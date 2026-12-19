#pragma once

#include <string>

inline void TimeServiceApplySavedTimeZone() {}
inline std::string TimeServiceLoadNtpServer() { return "pool.ntp.org"; }
inline bool TimeServiceTimeIsValid() { return true; }
