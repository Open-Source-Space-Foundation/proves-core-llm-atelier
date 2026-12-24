module Components {

  @ Reboots the board on a FATAL event
  passive component FatalHandler {

    @ FATAL event receive port
    sync input port FatalReceive: Svc.FatalEvent

  }

}
