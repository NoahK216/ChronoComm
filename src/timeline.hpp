#pragma once

#include <limits>
#include <stdexcept>

// TimeLine's minimum-RTT exchange. Offsets are sender minus receiver, in
// seconds. timestamp_s is the responding receiver's clock reading, so the
// drift model can be evaluated directly at each receiver completion timestamp.
struct TimeLine {
  double offset_s = 0;
  double timestamp_s = 0;
  double rtt_s = std::numeric_limits<double>::infinity();

  void observe(double send_s, double receiver_s, double receive_s) {
    const double rtt = receive_s - send_s;
    if (rtt < rtt_s) {
      rtt_s = rtt;
      timestamp_s = receiver_s;
      offset_s = send_s + rtt / 2 - receiver_s;
    }
  }

  double offset_at(const TimeLine &after, double receiver_s) const {
    if (!(after.timestamp_s > timestamp_s))
      throw std::runtime_error("clock-sync timestamps must increase");
    const double fraction =
        (receiver_s - timestamp_s) / (after.timestamp_s - timestamp_s);
    return offset_s + fraction * (after.offset_s - offset_s);
  }
};
