//
//  EventRing.cpp - WiFiAirPortBrcm
//
#include "EventRing.hpp"
#include <string.h>

namespace wab {

void EventRing::attach(uint8_t *ring, uint32_t bytes, RingState *state) {
    ring_ = ring;
    bytes_ = bytes;
    state_ = state;
    write_ = 0;
    sequence_ = 0;
    memset(ring, 0, bytes);
    memset(state, 0, sizeof(*state));
}

void EventRing::copyIn(uint32_t at, const uint8_t *data, uint32_t length) {
    const uint32_t start = at % bytes_;
    const uint32_t first = length < bytes_ - start ? length : bytes_ - start;
    memcpy(ring_ + start, data, first);
    if (length > first)
        memcpy(ring_, data + first, length - first);
}

bool EventRing::write(const char *interface, uint32_t message, const uint8_t *data, uint32_t length,
                      uint64_t seconds, uint32_t microseconds) {
    if (!ring_ || length > kMaxEventData)
        return false;
    // The read position belongs to airportd: read it once and check it
    const uint32_t read = *const_cast<volatile uint32_t *>(&state_->read);
    if (read >= bytes_ || (read & 3))
        return false;
    const uint32_t free = read > write_ ? read - write_ : bytes_ - write_ + read;
    const uint32_t padded = (length + 3) & ~3u;
    const uint32_t tail = bytes_ - write_;
    const uint32_t skipped = tail < sizeof(RingEntry) ? tail : 0;       // an entry header is never split
    const uint32_t total = skipped + static_cast<uint32_t>(sizeof(RingEntry)) + padded;
    if (total > free - 4)
        return false;
    for (uint32_t at = write_; at < write_ + skipped; at += 4) {
        const uint32_t pad = kEntryPad;
        memcpy(ring_ + at, &pad, 4);
    }
    const uint32_t begin = skipped ? 0 : write_;
    auto entry = reinterpret_cast<RingEntry *>(ring_ + begin);
    auto state = reinterpret_cast<volatile uint32_t *>(&entry->state);
    *state = kEntryBusy;
    __sync_synchronize();
    entry->zero = 0;
    entry->sequence = ++sequence_;
    entry->seconds = seconds;
    entry->microseconds = microseconds;
    entry->length = static_cast<uint16_t>(length);
    entry->padding = static_cast<uint16_t>(padded - length);
    entry->message = message;
    memset(entry->interface, 0, sizeof(entry->interface));
    for (size_t i = 0; i + 1 < sizeof(entry->interface) && interface[i]; ++i)
        entry->interface[i] = interface[i];
    copyIn(begin + sizeof(RingEntry), data, length);
    const uint8_t zeros[4] = {};
    copyIn(begin + sizeof(RingEntry) + length, zeros, padded - length);
    __sync_synchronize();
    *state = kEntryReady;
    write_ = (write_ + total) % bytes_;
    *const_cast<volatile uint32_t *>(&state_->write) = write_;
    __sync_synchronize();
    return true;
}

}
