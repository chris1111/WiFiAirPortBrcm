//
//  EventRing.hpp - WiFiAirPortBrcm
//  Writer side of the event ring read by airportd.
//
#pragma once
#include "Protocol.hpp"

namespace wab {

class EventRing {
public:
    void attach(uint8_t *ring, uint32_t bytes, RingState *state);
    // Returns false when the ring is full or was damaged by its reader
    bool write(const char *interface, uint32_t message, const uint8_t *data, uint32_t length,
               uint64_t seconds, uint32_t microseconds);
private:
    void copyIn(uint32_t at, const uint8_t *data, uint32_t length);
    uint8_t *ring_ {nullptr};
    uint32_t bytes_ {0};
    uint32_t write_ {0};
    uint16_t sequence_ {0};
    RingState *state_ {nullptr};
};

}
