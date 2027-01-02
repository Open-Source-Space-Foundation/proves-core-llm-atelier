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
    FW_ASSERT((path != nullptr) && (path[0] != '\0'));
    this->m_path = path;
}

// ----------------------------------------------------------------------
// Handler implementations for typed input ports
// ----------------------------------------------------------------------

void FsSpace ::run_handler(FwIndexType portNum, U32 context) {
    FW_ASSERT(this->m_path.length() > 0);
    FwSizeType freeBytes = 0;
    FwSizeType totalBytes = 0;
    const Os::FileSystem::Status status = Os::FileSystem::getFreeSpace(this->m_path.toChar(), totalBytes, freeBytes);
    if (status != Os::FileSystem::OP_OK) {
        this->log_WARNING_LO_FreeSpaceReadFailed(this->m_path, static_cast<Os::FileSystemStatus::T>(status));
        return;
    }
    this->log_WARNING_LO_FreeSpaceReadFailed_ThrottleClear();
    this->tlmWrite_FreeSpace(freeBytes);
    this->tlmWrite_TotalSpace(totalBytes);
}

}  // namespace Components
