// ======================================================================
// \title  FsSpace.hpp
// \author starchmd
// \brief  hpp file for FsSpace component implementation class
// ======================================================================

#ifndef Components_FsSpace_HPP
#define Components_FsSpace_HPP

#include <Fw/Types/String.hpp>

#include "PROVESFlightControllerReference/Components/FsSpace/FsSpaceComponentAc.hpp"

namespace Components {

class FsSpace final : public FsSpaceComponentBase {
  public:
    // ----------------------------------------------------------------------
    // Component construction and destruction
    // ----------------------------------------------------------------------

    //! Construct FsSpace object
    FsSpace(const char* const compName  //!< The component name
    );

    //! Destroy FsSpace object
    ~FsSpace();

    //! Report the volume that holds `path`.
    void configure(const char* path);

  private:
    // ----------------------------------------------------------------------
    // Handler implementations for typed input ports
    // ----------------------------------------------------------------------

    //! Handler implementation for run
    void run_handler(FwIndexType portNum,  //!< The port number
                     U32 context           //!< The call order
                     ) override;

    Fw::String m_path;
};

}  // namespace Components

#endif
