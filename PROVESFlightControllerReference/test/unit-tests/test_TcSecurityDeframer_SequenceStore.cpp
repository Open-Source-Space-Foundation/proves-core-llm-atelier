#include <gtest/gtest.h>

#include <cstring>

#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/SequenceStore.hpp"
#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/Validator.hpp"

using namespace Components;
using namespace Components::SequenceStore;

namespace {

constexpr std::uint32_t kWindow = 50000u;
const Slot kAbsent{SlotState::Absent, 0u};
const Slot kCorrupt{SlotState::Corrupt, 0u};

Slot valid(std::uint32_t value) {
    return Slot{SlotState::Valid, value};
}

bool replayAccepted(std::uint32_t captured, std::uint32_t restored, std::uint32_t window = kWindow) {
    const Ccsds355_0_B_2::TCSecurityHeader header{0u, captured};
    return validatePacket(header, restored, window) == PacketValidator::Status::Valid;
}

}  // namespace

TEST(SequenceStoreRecord, RoundTrips) {
    for (std::uint32_t value : {0u, 1u, 0x12345678u, 0xFFFFFFFFu}) {
        Record record;
        encode(value, record);
        std::uint32_t decoded = 0;
        ASSERT_TRUE(decode(record, decoded));
        EXPECT_EQ(decoded, value);
    }
}

TEST(SequenceStoreRecord, RejectsZeroedAndHalfWrittenRecords) {
    Record zeroed = {};
    std::uint32_t value = 0;
    EXPECT_FALSE(decode(zeroed, value));

    // The counter half of a new record landed over the old record's check
    Record old;
    Record next;
    encode(41u, old);
    encode(42u, next);
    Record torn;
    std::memcpy(&torn[0], &next[0], 4);
    std::memcpy(&torn[4], &old[4], 4);
    EXPECT_FALSE(decode(torn, value));
}

TEST(SequenceStoreWindow, AcceptsOneThroughHalfTheNumberSpace) {
    EXPECT_FALSE(windowValid(0u));  // would reject every frame and lock out authenticated uplink
    EXPECT_TRUE(windowValid(1u));
    EXPECT_TRUE(windowValid(kWindow));
    EXPECT_TRUE(windowValid(0x7FFFFFFFu));
    EXPECT_FALSE(windowValid(0x80000000u));  // old frames would look ahead
    EXPECT_FALSE(windowValid(0xFFFFFFFFu));
}

TEST(SequenceStoreRestore, NothingOnDiskIsAFreshBoardAtZero) {
    const Slot slots[kSlotCount] = {kAbsent, kAbsent};
    const Restored r = restore(slots, kAbsent, kWindow);
    EXPECT_EQ(r.source, Source::Fresh);
    EXPECT_EQ(r.value, 0u);
    EXPECT_EQ(r.writeSlot, 0u);
}

TEST(SequenceStoreRestore, TakesTheNewerSlotAndWritesTheOther) {
    const Slot slots[kSlotCount] = {valid(100u), valid(103u)};
    const Restored r = restore(slots, kAbsent, kWindow);
    EXPECT_EQ(r.source, Source::Record);
    EXPECT_EQ(r.value, 103u);
    EXPECT_EQ(r.writeSlot, 0u);
}

TEST(SequenceStoreRestore, OrdersSlotsAcrossTheWrap) {
    const Slot slots[kSlotCount] = {valid(2u), valid(0xFFFFFFFEu)};
    const Restored r = restore(slots, kAbsent, kWindow);
    EXPECT_EQ(r.value, 2u);
    EXPECT_EQ(r.writeSlot, 1u);
}

TEST(SequenceStoreRestore, TornSlotResumesOneMarginPastTheBackup) {
    const Slot slots[kSlotCount] = {valid(700u), kCorrupt};
    const Restored r = restore(slots, kAbsent, kWindow);
    EXPECT_EQ(r.source, Source::Backup);
    EXPECT_EQ(r.value, 700u + kMinRestoreMargin);
    EXPECT_EQ(r.writeSlot, 1u);  // the torn slot is rewritten first; the backup stays
}

TEST(SequenceStoreRestore, MarginIsTheWindowWhenTheWindowIsLarger) {
    EXPECT_EQ(restoreMargin(1u), kMinRestoreMargin);
    EXPECT_EQ(restoreMargin(kMaxWindow), kMaxWindow);
}

TEST(SequenceStoreRestore, NoReadableRecordResumesHalfTheNumberSpaceAway) {
    const Slot slots[kSlotCount] = {kCorrupt, kCorrupt};
    const Restored r = restore(slots, kAbsent, kWindow);
    EXPECT_EQ(r.source, Source::Unknown);
    EXPECT_EQ(r.value, kUnknownRestore);
    EXPECT_FALSE(replayAccepted(1u, r.value));
    EXPECT_FALSE(replayAccepted(kWindow, r.value));
}

TEST(SequenceStoreRestore, LegacyFileCarriesTheCounterAcrossTheUpgrade) {
    const Slot slots[kSlotCount] = {kAbsent, kAbsent};
    // Every instance shared the legacy file, so it may lag this one: resume one margin past it.
    const Restored r = restore(slots, valid(1234u), kWindow);
    EXPECT_EQ(r.source, Source::Backup);
    EXPECT_EQ(r.value, 1234u + kMinRestoreMargin);

    const Restored torn = restore(slots, kCorrupt, kWindow);
    EXPECT_EQ(torn.source, Source::Unknown);
}

TEST(SequenceStoreRestore, LegacyFileRescuesTornFirstUpgradeSlotWrite) {
    // If power is lost mid-write on slot 0 during the very first upgrade boot, no slot is valid yet,
    // so the valid legacy file still carries the counter forward as Backup.
    const Slot slots[kSlotCount] = {kCorrupt, kAbsent};
    const Restored r = restore(slots, valid(1234u), kWindow);
    EXPECT_EQ(r.source, Source::Backup);
    EXPECT_EQ(r.value, 1234u + kMinRestoreMargin);
    EXPECT_EQ(r.writeSlot, 0u);
}

TEST(SequenceStoreRestore, LegacyFileIsIgnoredOnceASlotHoldsARecord) {
    const Slot slots[kSlotCount] = {valid(10u), kAbsent};
    const Restored r = restore(slots, valid(9999u), kWindow);
    EXPECT_EQ(r.value, 10u);
}

// Persist the way the component does (one write per tick into writeSlot, which moves on success), tear the
// write in progress at every tick, and check that no frame accepted before the tear validates after restore,
// even with the smallest window, where the window alone would fall short of one tick of frames.
TEST(SequenceStoreRestore, TornWriteNeverReopensAnAcceptedFrame) {
    for (const std::uint32_t window : {1u, kWindow})
        for (std::uint32_t tearAt = 0; tearAt < 40; tearAt++) {
            Slot slots[kSlotCount] = {kAbsent, kAbsent};
            std::uint8_t writeSlot = restore(slots, kAbsent, kWindow).writeSlot;
            std::uint32_t accepted = 0;
            for (std::uint32_t tick = 0; tick <= tearAt; tick++) {
                accepted += 16u;  // a full second of minimal command frames, one sequence number each
                if (tick == tearAt) {
                    slots[writeSlot] = kCorrupt;
                } else {
                    slots[writeSlot] = valid(accepted);
                    writeSlot = static_cast<std::uint8_t>((writeSlot + 1u) % kSlotCount);
                }
            }
            const Restored r = restore(slots, kAbsent, window);
            for (std::uint32_t captured = 1; captured <= accepted; captured++) {
                ASSERT_FALSE(replayAccepted(captured, r.value, window))
                    << "window " << window << ", tear at tick " << tearAt << ", frame " << captured;
            }
        }
}
