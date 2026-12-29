// ======================================================================
// \title  SequenceStore.cpp
// \brief  On-disk record format and restore rules for the anti-replay counter
// ======================================================================

#include "SequenceStore.hpp"

namespace Components {
namespace SequenceStore {
namespace {

void putU32(std::uint32_t value, std::uint8_t* out) {
    out[0] = static_cast<std::uint8_t>(value >> 24);
    out[1] = static_cast<std::uint8_t>(value >> 16);
    out[2] = static_cast<std::uint8_t>(value >> 8);
    out[3] = static_cast<std::uint8_t>(value);
}

std::uint32_t getU32(const std::uint8_t* in) {
    return (static_cast<std::uint32_t>(in[0]) << 24) | (static_cast<std::uint32_t>(in[1]) << 16) |
           (static_cast<std::uint32_t>(in[2]) << 8) | static_cast<std::uint32_t>(in[3]);
}

//! U32 serial-number order (RFC 1982), matching the validator's wraparound handling
bool isAfter(std::uint32_t a, std::uint32_t b) {
    const std::uint32_t distance = a - b;
    return (distance != 0u) && (distance < 0x80000000u);
}

}  // namespace

void encode(std::uint32_t value, Record& record) {
    putU32(value, &record[0]);
    putU32(~value, &record[4]);
}

bool decode(const Record& record, std::uint32_t& value) {
    const std::uint32_t stored = getU32(&record[0]);
    if (getU32(&record[4]) != static_cast<std::uint32_t>(~stored)) {
        return false;
    }
    value = stored;
    return true;
}

std::uint32_t restoreMargin(std::uint32_t window) {
    return (window > kMinRestoreMargin) ? window : kMinRestoreMargin;
}

bool windowValid(std::uint32_t window) {
    return (window >= 1u) && (window <= kMaxWindow);
}

Restored restore(const Slot (&slots)[kSlotCount], Slot legacy, std::uint32_t window) {
    bool haveBest = false;
    bool fromLegacy = false;
    std::uint32_t best = 0;
    std::uint8_t bestSlot = kSlotCount;
    bool anyCorrupt = false;
    for (std::uint8_t i = 0; i < kSlotCount; i++) {
        if (slots[i].state == SlotState::Corrupt) {
            anyCorrupt = true;
        } else if ((slots[i].state == SlotState::Valid) && (!haveBest || isAfter(slots[i].value, best))) {
            haveBest = true;
            best = slots[i].value;
            bestSlot = i;
        }
    }

    // The legacy file is evidence only before the first slot write; after that it is stale.
    if (!haveBest) {
        if (legacy.state == SlotState::Valid) {
            haveBest = true;
            fromLegacy = true;
            best = legacy.value;
        } else if (legacy.state == SlotState::Corrupt) {
            anyCorrupt = true;
        }
    }

    // Overwrite the slot that does not hold the restored record, so it stays as the backup.
    const std::uint8_t writeSlot = (bestSlot == 0u) ? 1u : 0u;
    if (!haveBest) {
        return anyCorrupt ? Restored{Source::Unknown, kUnknownRestore, writeSlot}
                          : Restored{Source::Fresh, 0u, writeSlot};
    }
    // A corrupt slot was being written when the board lost power, with a value the backup may lag; the shared
    // legacy file may lag this instance. Resuming one margin ahead covers every frame accepted since that
    // record was written, provided those frames moved the counter by at most the margin in total (ordinary
    // commanding moves it by one per frame).
    if (anyCorrupt || fromLegacy) {
        return Restored{Source::Backup, best + restoreMargin(window), writeSlot};
    }
    return Restored{Source::Record, best, writeSlot};
}

}  // namespace SequenceStore
}  // namespace Components
