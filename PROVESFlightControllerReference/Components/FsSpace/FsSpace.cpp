// ======================================================================
// \title  FsSpace.cpp
// \author starchmd
// \brief  cpp file for FsSpace component implementation class
// ======================================================================

#include "PROVESFlightControllerReference/Components/FsSpace/FsSpace.hpp"

#include "Os/FileSystem.hpp"

namespace Components {

// ----------------------------------------------------------------------
// Component construction and destruction
// ----------------------------------------------------------------------

FsSpace ::FsSpace(const char* const compName) : FsSpaceComponentBase(compName) {}

FsSpace ::~FsSpace() {}

void FsSpace ::configure(const char* path) {
    this->m_path = path;
}

// ----------------------------------------------------------------------
// Handler implementations for typed input ports
// ----------------------------------------------------------------------

void FsSpace ::run_handler(FwIndexType portNum, U32 context) {
    FW_ASSERT(this->m_path != nullptr);
    FwSizeType freeBytes = 0;
    FwSizeType totalBytes = 0;
    const Os::FileSystem::Status status = Os::FileSystem::getFreeSpace(this->m_path, totalBytes, freeBytes);
    if (status != Os::FileSystem::OP_OK) {
        this->log_WARNING_LO_FreeSpaceReadFailed(Fw::LogStringArg(this->m_path),
                                                 static_cast<Os::FileSystemStatus::T>(status));
        return;
    }
    this->log_WARNING_LO_FreeSpaceReadFailed_ThrottleClear();
    this->tlmWrite_FreeSpace(freeBytes);
    this->tlmWrite_TotalSpace(totalBytes);
}

}  // namespace Components
