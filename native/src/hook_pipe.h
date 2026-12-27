#pragma once

#include <windows.h>
#include <cstddef>
#include <functional>
#include <string>

namespace hookpipe {

constexpr size_t kMaxMessage = 256 * 1024;

// One UTF-8 message per connection. Normal hooks drop the message if the pet is offline.
bool send(const std::string& utf8);
// Only a new prompt may start the bundled pet and wait for its listener.
bool sendOrLaunch(const std::string& utf8);

// Run on a worker thread with a manual-reset stop event. Both callbacks run on this thread.
void listen(HANDLE stopEvent, const std::function<void(const std::string&)>& onMessage,
            const std::function<void()>& onReady);

}  // namespace hookpipe
