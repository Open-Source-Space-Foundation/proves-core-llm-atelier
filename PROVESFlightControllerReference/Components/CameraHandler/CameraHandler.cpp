// ======================================================================
// \title  CameraHandler.cpp
// \author moises
// \brief  cpp file for CameraHandler component implementation class
//         Handles camera protocol processing and image file saving
// ======================================================================

#include "PROVESFlightControllerReference/Components/CameraHandler/CameraHandler.hpp"

#include <cstdio>
#include <cstring>

#include "Fw/Types/Assert.hpp"
#include "Fw/Types/BasicTypes.hpp"

namespace Components {

namespace {

// Protocol: <IMG_START><SIZE>[4-byte little-endian uint32]</SIZE>[image data]<IMG_END>
constexpr char IMG_START_TOKEN[] = "<IMG_START>";
constexpr char SIZE_TAG_TOKEN[] = "<SIZE>";
constexpr char SIZE_CLOSE_TAG_TOKEN[] = "</SIZE>";
constexpr char PONG_TOKEN[] = "PONG";

constexpr U32 IMG_START_LEN = sizeof(IMG_START_TOKEN) - 1;
constexpr U32 SIZE_TAG_LEN = sizeof(SIZE_TAG_TOKEN) - 1;
constexpr U32 SIZE_VALUE_LEN = 4;  // little-endian uint32
constexpr U32 SIZE_CLOSE_TAG_LEN = sizeof(SIZE_CLOSE_TAG_TOKEN) - 1;
constexpr U32 PONG_LEN = sizeof(PONG_TOKEN) - 1;

constexpr U32 SIZE_TAG_OFFSET = IMG_START_LEN;
constexpr U32 SIZE_VALUE_OFFSET = SIZE_TAG_OFFSET + SIZE_TAG_LEN;
constexpr U32 SIZE_CLOSE_TAG_OFFSET = SIZE_VALUE_OFFSET + SIZE_VALUE_LEN;
constexpr U32 HEADER_SIZE = SIZE_CLOSE_TAG_OFFSET + SIZE_CLOSE_TAG_LEN;  // 28 bytes

//! Bytes kept between chunks while looking for a token: enough for the longest token minus one
constexpr U32 TOKEN_TAIL = IMG_START_LEN - 1;

static_assert(CameraHandler::PROTOCOL_BUFFER_SIZE >= HEADER_SIZE, "protocol buffer must hold a whole header");

//! Offset of the first occurrence of token in data, or size if there is none
U32 find(const U8* data, U32 size, const char* token, U32 tokenLen) {
    for (U32 i = 0; i + tokenLen <= size; ++i) {
        if (memcmp(&data[i], token, tokenLen) == 0) {
            return i;
        }
    }
    return size;
}

//! True when all received bytes after <IMG_START> still match the <SIZE> and </SIZE> tags
bool headerTagsMatchPrefix(const U8* buf, U32 len) {
    if (len > SIZE_TAG_OFFSET) {
        const U32 avail = len - SIZE_TAG_OFFSET;
        const U32 checkLen = (avail < SIZE_TAG_LEN) ? avail : SIZE_TAG_LEN;
        if (memcmp(&buf[SIZE_TAG_OFFSET], SIZE_TAG_TOKEN, checkLen) != 0) {
            return false;
        }
    }
    if (len > SIZE_CLOSE_TAG_OFFSET) {
        const U32 avail = len - SIZE_CLOSE_TAG_OFFSET;
        const U32 checkLen = (avail < SIZE_CLOSE_TAG_LEN) ? avail : SIZE_CLOSE_TAG_LEN;
        if (memcmp(&buf[SIZE_CLOSE_TAG_OFFSET], SIZE_CLOSE_TAG_TOKEN, checkLen) != 0) {
            return false;
        }
    }
    return true;
}

}  // namespace

// ----------------------------------------------------------------------
// Default monotonic stall clock
// ----------------------------------------------------------------------

bool CameraHandler::RawTimeClock::markNow() {
    return m_mark.now() == Os::RawTime::OP_OK;
}

bool CameraHandler::RawTimeClock::elapsed(Fw::TimeInterval& out) const {
    // A monotonic clock on flight (Zephyr uptime), so setting spacecraft time does not end a live transfer
    Os::RawTime now;
    return now.now() == Os::RawTime::OP_OK && now.getTimeInterval(m_mark, out) == Os::RawTime::OP_OK;
}

// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

CameraHandler ::CameraHandler(const char* const compName, StallClock* clock)
    : CameraHandlerComponentBase(compName), m_clock(clock != nullptr ? clock : &m_defaultClock) {}

CameraHandler ::~CameraHandler() {
    if (m_state == RxState::RECEIVING) {
        m_file.close();
    }
}

// ----------------------------------------------------------------------
// Handler implementations for typed input ports
// ----------------------------------------------------------------------

void CameraHandler ::dataIn_handler(FwIndexType portNum, Fw::Buffer& buffer, const Drv::ByteStreamStatus& status) {
    // PayloadCom owns the buffer and returns it to the driver
    if (status != Drv::ByteStreamStatus::OP_OK) {
        if (m_state == RxState::RECEIVING) {
            endTransfer(TransferEnd::WRITE_FAILED);
        }
        return;
    }
    if (!buffer.isValid()) {
        return;
    }

    expireStalledTransfer();
    consume(buffer.getData(), static_cast<U32>(buffer.getSize()));
}

// ----------------------------------------------------------------------
// Handler implementations for commands
// ----------------------------------------------------------------------

void CameraHandler ::TAKE_IMAGE_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    // While a transfer is open, the next image's bytes would be taken as the rest of this one
    expireStalledTransfer();
    if (rejectIfReceiving(opCode, cmdSeq)) {
        return;
    }
    sendCommand(opCode, cmdSeq, Fw::CmdStringArg("snap"));
}

void CameraHandler ::PING_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    expireStalledTransfer();
    if (rejectIfReceiving(opCode, cmdSeq)) {
        return;
    }
    this->m_waiting_for_pong = true;
    sendCommand(opCode, cmdSeq, Fw::CmdStringArg("ping"));
}

void CameraHandler ::SEND_COMMAND_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, const Fw::CmdStringArg& cmd) {
    // Raw pass-through is intentionally allowed while RECEIVING for operator recovery/debug
    expireStalledTransfer();
    sendCommand(opCode, cmdSeq, cmd);
}

bool CameraHandler ::rejectIfReceiving(FwOpcodeType opCode, U32 cmdSeq) {
    if (m_state == RxState::RECEIVING) {
        this->log_WARNING_LO_FailedCommandCurrentlyReceiving();
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return true;
    }
    return false;
}

void CameraHandler ::sendCommand(FwOpcodeType opCode, U32 cmdSeq, const Fw::CmdStringArg& cmd) {
    // Append newline to command to send to PayloadCom
    Fw::CmdStringArg tempCmd = cmd;
    tempCmd += "\n";
    Fw::Buffer commandBuffer(reinterpret_cast<U8*>(const_cast<char*>(tempCmd.toChar())), tempCmd.length());

    // Send command to PayloadCom (which will forward to UART)
    this->commandOut_out(0, commandBuffer, Drv::ByteStreamStatus::OP_OK);

    Fw::LogStringArg logCmd(cmd);
    this->log_ACTIVITY_HI_CommandSuccess(logCmd);
    this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::OK);
}

// ----------------------------------------------------------------------
// Receiver
// ----------------------------------------------------------------------

void CameraHandler ::consume(const U8* data, U32 size) {
    while (size > 0) {
        U32 used = 0;
        if (m_state == RxState::RECEIVING) {
            used = writeImageBytes(data, size);
        } else {
            // Take what fits; a chunk larger than the buffer is parsed in pieces
            const U32 space = PROTOCOL_BUFFER_SIZE - m_protocolBufferSize;
            used = (size < space) ? size : space;
            memcpy(&m_protocolBuffer[m_protocolBufferSize], data, used);
            m_protocolBufferSize += used;
            parseProtocolBuffer();
        }
        data += used;
        size -= used;
    }
}

void CameraHandler ::parseProtocolBuffer() {
    while (m_state == RxState::IDLE) {
        const U32 pong = find(m_protocolBuffer, m_protocolBufferSize, PONG_TOKEN, PONG_LEN);
        const U32 start = find(m_protocolBuffer, m_protocolBufferSize, IMG_START_TOKEN, IMG_START_LEN);

        if (pong < start) {
            if (m_waiting_for_pong) {
                this->log_ACTIVITY_HI_PongReceived();
                m_waiting_for_pong = false;
            } else {
                this->log_WARNING_HI_BadPongReceived();
            }
            dropProtocolBytes(pong + PONG_LEN);
            continue;
        }

        if (start == m_protocolBufferSize) {
            // No token: keep only a tail that could be the start of one split across chunks
            if (m_protocolBufferSize > TOKEN_TAIL) {
                dropProtocolBytes(m_protocolBufferSize - TOKEN_TAIL);
            }
            return;
        }

        dropProtocolBytes(start);
        if (!headerTagsMatchPrefix(m_protocolBuffer, m_protocolBufferSize)) {
            // Corrupted or truncated <IMG_START>: discard it immediately so subsequent PONGs/headers are not trapped
            this->log_WARNING_HI_InvalidImageHeader(0);
            dropProtocolBytes(1);
            continue;
        }
        if (m_protocolBufferSize < HEADER_SIZE) {
            return;  // Wait for the rest of the header
        }

        const U32 imageSize = static_cast<U32>(m_protocolBuffer[SIZE_VALUE_OFFSET]) |
                              (static_cast<U32>(m_protocolBuffer[SIZE_VALUE_OFFSET + 1]) << 8) |
                              (static_cast<U32>(m_protocolBuffer[SIZE_VALUE_OFFSET + 2]) << 16) |
                              (static_cast<U32>(m_protocolBuffer[SIZE_VALUE_OFFSET + 3]) << 24);
        if (imageSize == 0 || imageSize > MAX_IMAGE_SIZE) {
            // Corrupted size: skip this <IMG_START> and look for the next one
            this->log_WARNING_HI_InvalidImageHeader(imageSize);
            dropProtocolBytes(1);
            continue;
        }

        dropProtocolBytes(HEADER_SIZE);
        beginTransfer(imageSize);
        if (m_state == RxState::RECEIVING) {
            // Image bytes that arrived with the header
            if (m_protocolBufferSize > 0) {
                dropProtocolBytes(writeImageBytes(m_protocolBuffer, m_protocolBufferSize));
            }
        } else {
            // The file did not open, so the image bytes that follow are not protocol data
            dropProtocolBytes(m_protocolBufferSize);
        }
    }
}

void CameraHandler ::dropProtocolBytes(U32 count) {
    FW_ASSERT(count <= m_protocolBufferSize, static_cast<FwAssertArgType>(count),
              static_cast<FwAssertArgType>(m_protocolBufferSize));
    memmove(m_protocolBuffer, &m_protocolBuffer[count], m_protocolBufferSize - count);
    m_protocolBufferSize -= count;
}

U32 CameraHandler ::writeImageBytes(const U8* data, U32 size) {
    FW_ASSERT(m_state == RxState::RECEIVING);
    if (size == 0) {
        return 0;
    }
    const U32 remaining = m_expected_size - m_bytes_received;
    const U32 toWrite = (size < remaining) ? size : remaining;

    U32 written = 0;
    while (written < toWrite) {
        FwSizeType chunk = static_cast<FwSizeType>(toWrite - written);
        if (m_file.write(&data[written], chunk, Os::File::WaitType::WAIT) != Os::File::OP_OK || chunk == 0) {
            endTransfer(TransferEnd::WRITE_FAILED);
            return toWrite;
        }
        written += static_cast<U32>(chunk);
    }
    m_bytes_received += toWrite;
    (void)m_clock->markNow();

    // Progress events at 25%, 50%, 75%
    const U8 percent = static_cast<U8>((static_cast<U64>(m_bytes_received) * 100) / m_expected_size);
    static const U8 MILESTONES[] = {25, 50, 75};
    for (const U8 milestone : MILESTONES) {
        if (percent >= milestone && m_lastMilestone < milestone) {
            this->log_ACTIVITY_HI_ImageTransferProgress(milestone, m_bytes_received, m_expected_size);
            m_lastMilestone = milestone;
            break;
        }
    }
    this->tlmWrite_BytesReceived(m_bytes_received);

    if (m_bytes_received == m_expected_size) {
        endTransfer(TransferEnd::COMPLETE);
    }
    return toWrite;
}

void CameraHandler ::beginTransfer(U32 imageSize) {
    FW_ASSERT(m_state == RxState::IDLE);

    U32 count = 0;
    if (!readImageCount(count)) {
        count = 0;
    }
    char filename[64];
    snprintf(filename, sizeof(filename), IMAGE_PATH_FORMAT, this->cam_number, count + 1);
    m_currentFilename = filename;
    writeImageCount(count + 1);

    if (m_file.open(m_currentFilename.c_str(), Os::File::OPEN_WRITE) != Os::File::OP_OK) {
        this->log_WARNING_HI_CommandError(Fw::LogStringArg("Failed to open file"));
        return;
    }

    m_state = RxState::RECEIVING;
    m_expected_size = imageSize;
    m_bytes_received = 0;
    m_lastMilestone = 0;
    (void)m_clock->markNow();
    this->log_ACTIVITY_HI_ImageTransferStarted(imageSize);
    emitTransferTlm();
}

void CameraHandler ::endTransfer(TransferEnd how) {
    FW_ASSERT(m_state == RxState::RECEIVING);
    m_file.close();
    m_state = RxState::IDLE;

    const Fw::LogStringArg path(m_currentFilename.c_str());
    switch (how) {
        case TransferEnd::COMPLETE:
            m_images_saved++;
            this->log_ACTIVITY_HI_ImageTransferComplete(path, m_bytes_received);
            this->tlmWrite_ImagesSaved(m_images_saved);
            break;
        case TransferEnd::WRITE_FAILED:
            m_file_error_count++;
            this->log_WARNING_HI_CommandError(Fw::LogStringArg("File write error"));
            this->tlmWrite_FileErrorCount(m_file_error_count);
            break;
        case TransferEnd::STALLED:
            this->log_WARNING_HI_ImageTransferStalled(path, m_bytes_received, m_expected_size);
            break;
        default:
            FW_ASSERT(0, static_cast<FwAssertArgType>(how));
    }

    m_expected_size = 0;
    m_bytes_received = 0;
    m_lastMilestone = 0;
    emitTransferTlm();
}

void CameraHandler ::expireStalledTransfer() {
    if (m_state != RxState::RECEIVING) {
        return;
    }
    Fw::TimeInterval idle;
    if (!m_clock->elapsed(idle)) {
        return;
    }
    if (idle >= Fw::TimeInterval(STALL_TIMEOUT_MS / 1000, (STALL_TIMEOUT_MS % 1000) * 1000)) {
        endTransfer(TransferEnd::STALLED);
    }
}

void CameraHandler ::emitTransferTlm() {
    const bool receiving = (m_state == RxState::RECEIVING);
    this->tlmWrite_BytesReceived(m_bytes_received);
    this->tlmWrite_ExpectedSize(m_expected_size);
    this->tlmWrite_IsReceiving(receiving);
    this->tlmWrite_FileOpen(receiving);
}

bool CameraHandler ::readImageCount(U32& count) {
    Os::File file;
    U8 buffer[sizeof(U32)];
    Fw::ExternalSerializeBuffer deserializer(buffer, sizeof(buffer));

    // Open the file for reading
    Os::File::Status status = file.open(IMAGE_COUNT_PATH, Os::File::OPEN_READ);
    if (status != Os::File::OP_OK) {
        file.close();
        this->log_WARNING_HI_FileReadError();
        return false;
    }

    FwSizeType size = sizeof(buffer);
    status = file.read(buffer, size);
    file.close();

    if (status != Os::File::OP_OK || size != sizeof(buffer)) {
        this->log_WARNING_HI_FileReadError();
        return false;
    }

    deserializer.setBuffLen(size);
    Fw::SerializeStatus serialize_status = deserializer.deserializeTo(count);
    if (serialize_status != Fw::SerializeStatus::FW_SERIALIZE_OK) {
        this->log_WARNING_HI_FileReadError();
        return false;
    }
    return true;
}

bool CameraHandler ::writeImageCount(U32 count) {
    Os::File file;
    U8 buffer[sizeof(U32)];
    Fw::ExternalSerializeBuffer serializer(buffer, sizeof(buffer));

    Fw::SerializeStatus serialize_status = serializer.serializeFrom(count);
    FW_ASSERT(serialize_status == Fw::SerializeStatus::FW_SERIALIZE_OK);

    Os::File::Status status = file.open(IMAGE_COUNT_PATH, Os::File::OPEN_CREATE, Os::File::OVERWRITE);
    if (status != Os::File::OP_OK) {
        this->log_WARNING_HI_FileWriteError();
        file.close();
        return false;
    }

    FwSizeType size = sizeof(buffer);
    status = file.write(buffer, size);
    file.close();
    return (status == Os::File::OP_OK && size == sizeof(buffer));
}

}  // namespace Components
