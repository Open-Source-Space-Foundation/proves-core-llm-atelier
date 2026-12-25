// ======================================================================
// \title  TcSecurityDeframer.cpp
// \brief  cpp file for TcSecurityDeframer component implementation class
// ======================================================================

#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/TcSecurityDeframer.hpp"

#include <FprimeExtras/Utilities/FileHelper/FileHelper.hpp>
#include <Fw/Log/LogString.hpp>
#include <Os/FileSystem.hpp>
#include <utility>

#include "Authenticator.hpp"
#include "PROVESFlightControllerReference/Components/TcSecurityDeframer/FppConstantsAc.hpp"
#include "TcSecurityDeframer.hpp"
#include "Types.hpp"

// Include generated header with default key (generated at build time)
#include "AuthDefaultKey.h"

namespace Components {
namespace {

//! The single file every instance shared before the slot format; read once to carry the counter across the upgrade
#ifdef BUILD_UT
// Unit tests run on the host, where "/" may not be writable; a relative path lands in the working directory.
constexpr const char* kLegacySequenceNumberFile = "TcSecurityDeframerTester_legacy_sequence_number.txt";
#else
constexpr const char* kLegacySequenceNumberFile = "//sequence_number.txt";
#endif

}  // namespace

// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

TcSecurityDeframer ::TcSecurityDeframer(const char* const compName)
    : TcSecurityDeframerComponentBase(compName),
      m_sequenceNumber(0),
      m_sequenceNumberWindow(0),
      m_persistedSequenceNumber(0),
      m_persistBothSlots(false),
      m_writeSlot(0),
      m_hmacKeyId(0) {}

TcSecurityDeframer ::~TcSecurityDeframer() {}

// ----------------------------------------------------------------------
// Handler implementations for typed input ports
// ----------------------------------------------------------------------

void TcSecurityDeframer ::dataIn_handler(FwIndexType portNum, Fw::Buffer& data, const ComCfg::FrameContext& context) {
    ComCfg::FrameContext contextOut = context;
    contextOut.set_authenticated(false);

    // TcDeframer has already stripped the TC Primary Header and FECF, so the buffer is:
    //   [Security Header: SPI(2)+SeqNum(4)] [Data Field] [Security Trailer: MAC(16)]

    // --- Parse Security Header and Trailer ---
    const Ccsds355_0_B_2::TcTransferFrame::Parser::Result parseResult =
        Ccsds355_0_B_2::parse(data.getData(), data.getSize());
    if (parseResult.status != Ccsds355_0_B_2::TcTransferFrame::Parser::Status::Ok) {
        // The frame is too short to contain the security fields, so it cannot be stripped
        // for downstream deframing. Return buffer ownership upstream and drop the frame.
        this->log_WARNING_HI_ParsingFailed(static_cast<PacketParserStatus::T>(parseResult.status));
        this->dataReturnOut_out(0, data, contextOut);
        return;
    }
    this->log_WARNING_HI_ParsingFailed_ThrottleClear();

    {
        Os::ScopeLock lock(this->m_sequenceNumberLock);
        const U32 lastAccepted = this->m_sequenceNumber.load();

        // --- Validate SPI and anti-replay sequence number ---
        const PacketValidator::Status validationStatus =
            validatePacket(parseResult.securityHeader, lastAccepted, this->m_sequenceNumberWindow);

        if (validationStatus == PacketValidator::Status::SpiInvalid) {
            this->log_WARNING_HI_SpiInvalid(parseResult.securityHeader.spi);
        } else if (validationStatus == PacketValidator::Status::SequenceNumberInvalid) {
            this->log_WARNING_HI_SequenceNumberInvalid(parseResult.securityHeader.sequenceNumber, lastAccepted,
                                                       this->m_sequenceNumberWindow);
        } else {
            this->log_WARNING_HI_SpiInvalid_ThrottleClear();
            this->log_WARNING_HI_SequenceNumberInvalid_ThrottleClear();

            // --- Authenticate: HMAC over Security Header + Data Field ---
            const PacketAuthenticator::AuthenticationResult authResult =
                authenticatePacket(data.getData(), data.getSize(), parseResult.securityTrailer.mac, this->m_hmacKeyId);

            if (authResult.status != PacketAuthenticator::AuthenticationStatus::Authenticated) {
                this->log_WARNING_HI_AuthenticationFailed(static_cast<PacketAuthenticatorStatus::T>(authResult.status),
                                                          authResult.psaStatus);
            } else {
                this->log_WARNING_HI_AuthenticationFailed_ThrottleClear();

                // --- Accept: advance the sequence number ---
                // Only fully verified frames advance the counter (issue #426). No filesystem I/O
                // here: run_handler persists the counter (see SDD, Sequence Number Persistence).
                const U32 accepted = parseResult.securityHeader.sequenceNumber;
                this->m_sequenceNumber.store(accepted);
                this->tlmWrite_CurrentSequenceNumber(accepted);
                contextOut.set_authenticated(true);
            }
        }
    }

    // Forward only the Data Field per CCSDS 355.0-B-2 §3.3.3.3:
    //   start = first octet after Security Header
    //   end   = last octet of the Transfer Frame Data Field (excluding Security Trailer)
    // Unverified frames are forwarded with authenticated=false; the router enforces
    // the reject-or-bypass policy.
    data.advance(Ccsds355_0_B_2::kTCSecurityHeaderSize);
    data.setSize(data.getSize() - Ccsds355_0_B_2::kTCSecurityTrailer);

    this->dataOut_out(0, data, contextOut);
}

void TcSecurityDeframer ::dataReturnIn_handler(FwIndexType portNum,
                                               Fw::Buffer& data,
                                               const ComCfg::FrameContext& context) {
    // Restore the original buffer pointer and size stripped in dataIn_handler so the
    // upstream BufferManager deallocates the exact allocation it originally handed out.
    data.advance(-static_cast<FwSignedSizeType>(Ccsds355_0_B_2::kTCSecurityHeaderSize));
    data.setSize(data.getSize() + Ccsds355_0_B_2::kTCSecurityTrailer);

    this->dataReturnOut_out(0, data, context);
}

void TcSecurityDeframer ::run_handler(FwIndexType portNum, U32 context) {
    this->persistIfChanged();
}

void TcSecurityDeframer ::prepareForReboot_handler(FwIndexType portNum) {
    // The frame that commanded this reboot advanced the counter microseconds ago; without this flush it
    // would still be valid after the reboot. The write is serialized against a tick write in progress.
    this->persistIfChanged();
}

// ----------------------------------------------------------------------
// Handler implementations for commands
// ----------------------------------------------------------------------

void TcSecurityDeframer ::GET_SEQ_NUM_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    Os::ScopeLock lock(this->m_sequenceNumberLock);

    // Log the successful sequence number get
    this->log_ACTIVITY_HI_SequenceNumberGet(this->m_sequenceNumber.load());

    // Return success response
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

void TcSecurityDeframer ::SET_SEQ_NUM_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, U32 seq_num) {
    Os::ScopeLock lock(this->m_sequenceNumberLock);
    Os::ScopeLock persistLock(this->m_persistLock);

    // Write both slots immediately, so a value below the old counter cannot lose to the other slot on restore.
    // If the second write fails, the first slot holds the rejected seq_num; marking m_persistBothSlots makes
    // the next persistIfChanged() (1 Hz tick or prepareForReboot) rewrite the unchanged counter into both
    // slots so a subsequent reboot cannot restore the rejected seq_num.
    if (this->writeBothSlots(seq_num) != Os::File::OP_OK) {
        this->m_persistBothSlots = true;
        this->m_persistedSequenceNumber = this->m_sequenceNumber.load() - 1;
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }

    // Set runtime sequence number to the new value; it is now on disk
    this->m_sequenceNumber.store(seq_num);
    this->m_persistBothSlots = false;
    this->m_persistedSequenceNumber = seq_num;

    // Telemeter the updated sequence number
    this->tlmWrite_CurrentSequenceNumber(seq_num);

    // Log the successful sequence number set
    this->log_ACTIVITY_HI_SequenceNumberSet(seq_num);

    // Return success response
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

// ----------------------------------------------------------------------
// Parameter hooks
// ----------------------------------------------------------------------

void TcSecurityDeframer ::parameterUpdated(FwPrmIdType id) {
    if (id == PARAMID_SEQ_NUM_WINDOW) {
        const U32 window = this->windowFromParam();
        Os::ScopeLock lock(this->m_sequenceNumberLock);
        this->m_sequenceNumberWindow = window;
    }
}

void TcSecurityDeframer ::parameterLoaded(FwPrmIdType id, Fw::ParamValid valid) {}

// ----------------------------------------------------------------------
// Public helper methods
// ----------------------------------------------------------------------

void TcSecurityDeframer ::configure(const char* fileBase) {
    FW_ASSERT(fileBase != nullptr);
    const U32 window = this->windowFromParam();
    Os::ScopeLock lock(this->m_sequenceNumberLock);
    Os::ScopeLock persistLock(this->m_persistLock);
    this->m_sequenceNumberWindow = window;

    SequenceStore::Slot slots[SequenceStore::kSlotCount];
    bool anyValid = false;
    for (U8 i = 0; i < SequenceStore::kSlotCount; i++) {
        this->m_slotPaths[i].format("%s.%u", fileBase, static_cast<unsigned>(i));
        slots[i] = this->readSlot(this->m_slotPaths[i]);
        anyValid = anyValid || (slots[i].state == SequenceStore::SlotState::Valid);
    }
    const SequenceStore::Slot legacy =
        anyValid ? SequenceStore::Slot{SequenceStore::SlotState::Absent, 0} : this->readLegacy();

    const SequenceStore::Restored restored = SequenceStore::restore(slots, legacy, window);
    this->m_writeSlot = restored.writeSlot;
    U32 sequenceNumber = restored.value;
    bool ahead =
        (restored.source == SequenceStore::Source::Backup) || (restored.source == SequenceStore::Source::Unknown);

    if (restored.source == SequenceStore::Source::Fresh) {
        // Missing files mean a factory-fresh board only if the volume takes a write: an unmounted or failed
        // volume also shows no files, and starting that board at 0 would reopen every captured frame.
        if (this->writeSequenceNumber(0) != Os::File::OP_OK) {
            sequenceNumber = SequenceStore::kUnknownRestore;
            ahead = true;
        }
    }
    this->m_sequenceNumber.store(sequenceNumber);

    if (ahead) {
        // Both slots, the unreadable one first, so another reboot before the counter moves restores this same
        // value instead of jumping again. A failed write leaves the first tick to retry both slots.
        const bool written = (this->writeBothSlots(sequenceNumber) == Os::File::OP_OK);
        this->m_persistBothSlots = !written;
        this->m_persistedSequenceNumber = written ? sequenceNumber : (sequenceNumber - 1);
        this->log_WARNING_HI_SequenceNumberRestoredAhead(sequenceNumber);
    } else {
        this->m_persistBothSlots = false;
        this->m_persistedSequenceNumber = sequenceNumber;
    }

    // Telemeter the current sequence number
    this->tlmWrite_CurrentSequenceNumber(sequenceNumber);

    // Import the HMAC key
    PacketAuthenticator::KeyImportResult result = importHmacKey(AUTH_DEFAULT_KEY, this->m_hmacKeyId);
    FW_ASSERT(result.status == PacketAuthenticator::KeyImportStatus::Success);
}

// ----------------------------------------------------------------------
// Private helper methods
// ----------------------------------------------------------------------

TcSecurityDeframer::PathStatus TcSecurityDeframer ::presence(const char* path) {
    // The Zephyr Os::File reports every failed open as OTHER_ERROR, so absence is asked of the filesystem.
    // Only a definite DOESNT_EXIST counts as absent; any other stat error or non-file may hide a record.
    Os::FileSystem::PathType type = Os::FileSystem::NOT_EXIST;
    const Os::FileSystem::Status status = Os::FileSystem::getSingleton()._getPathType(path, type);
    if (status == Os::FileSystem::DOESNT_EXIST) {
        return PathStatus::Absent;
    }
    if ((status != Os::FileSystem::OP_OK) || (type != Os::FileSystem::FILE)) {
        this->log_WARNING_HI_SequenceNumberReadFailed(Os::FileStatus::OTHER_ERROR);
        return PathStatus::Error;
    }
    return PathStatus::File;
}

SequenceStore::Slot TcSecurityDeframer ::readSlot(const Fw::StringBase& path) {
    const PathStatus present = this->presence(path.toChar());
    if (present == PathStatus::Absent) {
        return SequenceStore::Slot{SequenceStore::SlotState::Absent, 0};
    }
    if (present == PathStatus::Error) {
        return SequenceStore::Slot{SequenceStore::SlotState::Corrupt, 0};
    }
    SequenceStore::Record record;
    Fw::Buffer buffer(record, sizeof(record));
    Os::File::Status status = Utilities::FileHelper::readFromFile(path.toChar(), buffer);
    U32 value = 0;
    if ((status == Os::File::OP_OK) && !SequenceStore::decode(record, value)) {
        status = Os::File::OTHER_ERROR;
    }
    if (status != Os::File::OP_OK) {
        this->log_WARNING_HI_SequenceNumberReadFailed(static_cast<Os::FileStatus::T>(status));
        return SequenceStore::Slot{SequenceStore::SlotState::Corrupt, 0};
    }
    return SequenceStore::Slot{SequenceStore::SlotState::Valid, value};
}

SequenceStore::Slot TcSecurityDeframer ::readLegacy() {
    const PathStatus present = this->presence(kLegacySequenceNumberFile);
    if (present == PathStatus::Absent) {
        return SequenceStore::Slot{SequenceStore::SlotState::Absent, 0};
    }
    if (present == PathStatus::Error) {
        return SequenceStore::Slot{SequenceStore::SlotState::Corrupt, 0};
    }
    U32 value = 0;
    const Os::File::Status status = Utilities::FileHelper::readFromFile(kLegacySequenceNumberFile, value);
    if (status != Os::File::OP_OK) {
        this->log_WARNING_HI_SequenceNumberReadFailed(static_cast<Os::FileStatus::T>(status));
        return SequenceStore::Slot{SequenceStore::SlotState::Corrupt, 0};
    }
    return SequenceStore::Slot{SequenceStore::SlotState::Valid, value};
}

Os::File::Status TcSecurityDeframer ::writeSequenceNumber(const U32 value) {
    SequenceStore::Record record;
    SequenceStore::encode(value, record);
    const Fw::Buffer buffer(record, sizeof(record));
    const Os::File::Status status =
        Utilities::FileHelper::writeToFile(this->m_slotPaths[this->m_writeSlot].toChar(), buffer);
    if (status != Os::File::OP_OK) {
        this->log_WARNING_HI_SequenceNumberWriteFailed(static_cast<Os::FileStatus::T>(status));
        return status;
    }
    this->log_WARNING_HI_SequenceNumberWriteFailed_ThrottleClear();
    this->m_writeSlot = static_cast<U8>((this->m_writeSlot + 1u) % SequenceStore::kSlotCount);
    return status;
}

Os::File::Status TcSecurityDeframer ::writeBothSlots(const U32 value) {
    const Os::File::Status status = this->writeSequenceNumber(value);
    return (status == Os::File::OP_OK) ? this->writeSequenceNumber(value) : status;
}

U32 TcSecurityDeframer ::windowFromParam() {
    Fw::ParamValid valid;
    const U32 window = this->paramGet_SEQ_NUM_WINDOW(valid);
    if (((valid == Fw::ParamValid::VALID) || (valid == Fw::ParamValid::DEFAULT)) &&
        SequenceStore::windowValid(window)) {
        this->log_WARNING_HI_SequenceNumberWindowInvalid_ThrottleClear();
        return window;
    }
    this->log_WARNING_HI_SequenceNumberWindowInvalid(window, DEFAULT_SEQ_NUM_WINDOW);
    return DEFAULT_SEQ_NUM_WINDOW;
}

void TcSecurityDeframer ::persistIfChanged() {
    // Only m_persistLock is taken here, never m_sequenceNumberLock: the frame-processing thread must not
    // wait on filesystem I/O. The counter is read under m_persistLock so a concurrent SET_SEQ_NUM (which
    // updates counter and bookkeeping together) cannot be undone by a stale snapshot, and the two
    // callers (run tick, prepareForReboot) cannot write the file concurrently.
    Os::ScopeLock lock(this->m_persistLock);
    const U32 current = this->m_sequenceNumber.load();
    if (!this->m_persistBothSlots && (current == this->m_persistedSequenceNumber)) {
        return;
    }

    // A failure is evented by writeSequenceNumber; the baseline is moved to (current - 1) so the next call
    // retries even if the counter has not advanced. When m_persistBothSlots is set (e.g. after a partial
    // SET_SEQ_NUM write), both slots must succeed before clearing the flag.
    const Os::File::Status status =
        this->m_persistBothSlots ? this->writeBothSlots(current) : this->writeSequenceNumber(current);
    if (status == Os::File::OP_OK) {
        this->m_persistBothSlots = false;
        this->m_persistedSequenceNumber = current;
    } else {
        this->m_persistedSequenceNumber = current - 1;
    }
}

}  // namespace Components
