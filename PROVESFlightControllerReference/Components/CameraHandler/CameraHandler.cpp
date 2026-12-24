// ======================================================================
// \title  CameraHandler.cpp
// \author moises
// \brief  cpp file for CameraHandler component implementation class
//         Handles camera protocol processing and image file saving
// ======================================================================

#include "PROVESFlightControllerReference/Components/CameraHandler/CameraHandler.hpp"

#include <cstdio>
#include <cstring>

#include "Fw/Time/TimeInterval.hpp"
#include "Fw/Types/Assert.hpp"
#include "Fw/Types/BasicTypes.hpp"

namespace Components {

namespace {

const U8 IMG_START_TOKEN[] = {'<', 'I', 'M', 'G', '_', 'S', 'T', 'A', 'R', 'T', '>'};
const U8 SIZE_TAG_TOKEN[] = {'<', 'S', 'I', 'Z', 'E', '>'};
const U8 SIZE_CLOSE_TAG_TOKEN[] = {'<', '/', 'S', 'I', 'Z', 'E', '>'};
const U8 PONG_TOKEN[] = {'P', 'O', 'N', 'G'};

//! Offset of the first occurrence of token in data, or size if there is none
U32 find(const U8* data, U32 size, const U8* token, U32 tokenLen) {
    for (U32 i = 0; i + tokenLen <= size; ++i) {
        if (memcmp(&data[i], token, tokenLen) == 0) {
            return i;
        }
    }
    return size;
}

}  // namespace

// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

CameraHandler ::CameraHandler(const char* const compName) : CameraHandlerComponentBase(compName) {
    static_assert(sizeof(IMG_START_TOKEN) == IMG_START_LEN, "IMG_START_LEN");
    static_assert(sizeof(SIZE_TAG_TOKEN) == SIZE_TAG_LEN, "SIZE_TAG_LEN");
    static_assert(sizeof(SIZE_CLOSE_TAG_TOKEN) == SIZE_CLOSE_TAG_LEN, "SIZE_CLOSE_TAG_LEN");
    static_assert(sizeof(PONG_TOKEN) == PONG_LEN, "PONG_LEN");
}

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
    if (m_state == RxState::RECEIVING) {
        (void)m_lastRxTime.now();
    }
}

// ----------------------------------------------------------------------
// Handler implementations for commands
// ----------------------------------------------------------------------

void CameraHandler ::TAKE_IMAGE_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    // While a transfer is open, the next image's bytes would be taken as the rest of this one
    expireStalledTransfer();
    if (m_state == RxState::RECEIVING) {
        this->log_WARNING_LO_FailedCommandCurrentlyReceiving();
        this->cmdResponse_out(opCode, cmdSeq, Fw::CmdResponse::EXECUTION_ERROR);
        return;
    }
    const char* takeImageCmd = "snap";
    SEND_COMMAND_cmdHandler(opCode, cmdSeq, Fw::CmdStringArg(takeImageCmd));
}

void CameraHandler ::PING_cmdHandler(FwOpcodeType opCode, U32 cmdSeq) {
    expireStalledTransfer();
    if (m_state == RxState::RECEIVING) {
        this->log_WARNING_LO_FailedCommandCurrentlyReceiving();
        return;
    }
    this->m_waiting_for_pong = true;
    const char* pingCmd = "ping";
    SEND_COMMAND_cmdHandler(opCode, cmdSeq, Fw::CmdStringArg(pingCmd));
}

void CameraHandler ::SEND_COMMAND_cmdHandler(FwOpcodeType opCode, U32 cmdSeq, const Fw::CmdStringArg& cmd) {
    expireStalledTransfer();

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
        if (m_protocolBufferSize < HEADER_SIZE) {
            return;  // Wait for the rest of the header
        }

        const U32 imageSize = static_cast<U32>(m_protocolBuffer[SIZE_VALUE_OFFSET]) |
                              (static_cast<U32>(m_protocolBuffer[SIZE_VALUE_OFFSET + 1]) << 8) |
                              (static_cast<U32>(m_protocolBuffer[SIZE_VALUE_OFFSET + 2]) << 16) |
                              (static_cast<U32>(m_protocolBuffer[SIZE_VALUE_OFFSET + 3]) << 24);
        const bool tagsValid =
            memcmp(&m_protocolBuffer[SIZE_TAG_OFFSET], SIZE_TAG_TOKEN, SIZE_TAG_LEN) == 0 &&
            memcmp(&m_protocolBuffer[SIZE_CLOSE_TAG_OFFSET], SIZE_CLOSE_TAG_TOKEN, SIZE_CLOSE_TAG_LEN) == 0;

        if (!tagsValid || imageSize == 0 || imageSize > MAX_IMAGE_SIZE) {
            // Corrupted header: skip this <IMG_START> and look for the next one
            this->log_WARNING_HI_InvalidImageHeader(imageSize);
            dropProtocolBytes(1);
            continue;
        }

        dropProtocolBytes(HEADER_SIZE);
        beginTransfer(imageSize);
        if (m_state == RxState::RECEIVING) {
            // Image bytes that arrived with the header
            dropProtocolBytes(writeImageBytes(m_protocolBuffer, m_protocolBufferSize));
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
    (void)m_lastRxTime.now();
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
    // A monotonic clock, so setting the spacecraft time does not end a live transfer
    Os::RawTime now;
    Fw::TimeInterval idle;
    if (now.now() != Os::RawTime::OP_OK || now.getTimeInterval(m_lastRxTime, idle) != Os::RawTime::OP_OK) {
        return;
    }
    if (idle >= Fw::TimeInterval(m_stallTimeoutMs / 1000, (m_stallTimeoutMs % 1000) * 1000)) {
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
