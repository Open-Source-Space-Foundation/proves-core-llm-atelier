// ======================================================================
// \title  SequenceStore.hpp
// \brief  On-disk record format and restore rules for the anti-replay counter
// ======================================================================

#pragma once

#include <cstddef>
#include <cstdint>

namespace Components {
namespace SequenceStore {

//! A record is the counter followed by its bitwise complement, both big-endian. A short, zeroed or
//! half-written file fails the check instead of reading back as a plausible counter.
constexpr std::size_t kRecordSize = 8;
using Record = std::uint8_t[kRecordSize];

//! The counter is kept in two slot files written alternately, so a power loss can tear only the slot
//! being written; the other still holds the last value written successfully.
constexpr std::uint8_t kSlotCount = 2;

//! Largest window that keeps U32 serial arithmetic unambiguous: a larger one would accept old frames
//! as if they were ahead.
constexpr std::uint32_t kMaxWindow = 0x7FFFFFFFu;

//! Least distance a Backup restore jumps past the newest readable record, whatever the window. A small
//! window alone could fall short of the frames accepted in the tick whose write was torn.
constexpr std::uint32_t kMinRestoreMargin = 1u << 20;

//! Restored value when there is no readable record at all: half the number space away from counters an
//! ordinary mission reaches, so no frame it captured validates. A fixed value cannot move past itself:
//! if storage stays unusable across boots, every boot restores this same value, and frames accepted
//! after the first such boot replay after the next one. Without storage there is no persisted counter.
constexpr std::uint32_t kUnknownRestore = 0x80000000u;

void encode(std::uint32_t value, Record& record);

//! Returns false when the record's check fails
bool decode(const Record& record, std::uint32_t& value);

//! True for 1..kMaxWindow. Zero rejects every frame and would lock out authenticated uplink.
bool windowValid(std::uint32_t window);

enum class SlotState {
    Absent,   //!< The file does not exist
    Valid,    //!< The file holds a record whose check passes
    Corrupt,  //!< The file exists but cannot be read, is short, or fails its check
};

struct Slot {
    SlotState state;
    std::uint32_t value;  //!< Meaningful only when state is Valid
};

enum class Source {
    Fresh,    //!< Nothing on disk: a factory-fresh board, counter 0
    Record,   //!< Restored from the newest valid record
    Backup,   //!< A record was unreadable, or only the legacy file was readable: newest record plus the margin
    Unknown,  //!< Files exist but none is readable: kUnknownRestore
};

struct Restored {
    Source source;
    std::uint32_t value;
    std::uint8_t writeSlot;  //!< Slot the next write goes to; never the one holding the restored record
};

//! Restore margin for a window: the larger of the window and kMinRestoreMargin
std::uint32_t restoreMargin(std::uint32_t window);

//! Chooses the counter to resume from. The legacy single-file record (pre-slot format) is used only when
//! no slot holds a valid record; it was shared by every instance and may lag one of them, so it restores
//! as Backup. A Backup or Unknown result lies ahead of every value the disk shows, so ground must
//! resynchronize. Backup covers the frames accepted since its record was written if they moved the counter
//! by at most restoreMargin(window) in total.
Restored restore(const Slot (&slots)[kSlotCount], Slot legacy, std::uint32_t window);

}  // namespace SequenceStore
}  // namespace Components
