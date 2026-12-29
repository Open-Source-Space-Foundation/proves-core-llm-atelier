---
title: Camera Handler
category: Hardware
---

# Components::CameraHandler

Passive component that handles camera specific payload capabilities.
  - Taking Images
  - Pinging

## Usage Examples
The camera handler can be commanded to take an image, after which it will forward a command to the PayloadCom component. It will then read in data from the PayloadCom until the image has finished sending.

### Typical Usage
Prior to taking a picture, the payload power loadswitch must be activated. Then "PING" the camera with the ping command. If the PING command returns successfully, then the camera is ready to take an image.

## Port Descriptions
| Name       | Description                                             |
|------------|---------------------------------------------------------|
| commandOut | Command to forward to the PayloadCom component          |
| dataIn     | Data received from the PayloadCom component             |

## Component States
| Name    | Description                                                                                      |
|---------|--------------------------------------------------------------------------------------------------|
| m_state | Explicit receiver state (`RxState::IDLE` parses protocol tokens; `RxState::RECEIVING` streams image bytes into `m_file`). The image file is open if and only if `m_state == RxState::RECEIVING`. |

## Commands
| Name         | Description                                                |
|--------------|------------------------------------------------------------|
| PING         | Send a ping to the camera – wait for a response            |
| TAKE_IMAGE   | Send "snap" command to the payload com component           |
| SEND_COMMAND | Send a user-specified command to the payload com component |

## Events
| Name | Description |
|---|---|
| CommandError | Failed to send command or perform file open/write during transfer |
| CommandSuccess | Command forwarded to PayloadCom |
| ImageTransferStarted | Image transfer began with expected byte size |
| ImageTransferProgress | Transfer reached 25%, 50%, or 75% progress milestone |
| ImageTransferComplete | Image transfer completed and file closed |
| FailedCommandCurrentlyReceiving | Command rejected because an image transfer is in progress |
| PongReceived | Expected `PONG` received after `PING` |
| BadPongReceived | Unsolicited `PONG` received |
| FileWriteError | Failed to write image counter file |
| FileReadError | Failed to read image counter file |
| ImageTransferStalled | Active transfer received no bytes for 5 s; partial file closed |
| InvalidImageHeader | Discarded image header with bad tags or invalid size |

## Telemetry
| Name | Description |
|---|---|
| BytesReceived | Number of bytes received so far in the current transfer |
| ExpectedSize | Expected total size of the image being received |
| IsReceiving | Whether currently receiving image data |
| FileOpen | Whether the image file is currently open for writing |
| FileErrorCount | Total number of file/transfer write errors encountered |
| ImagesSaved | Total number of images successfully saved |

## Unit Tests
Native F Prime component unit tests live in `test/ut/` (`make test-fprime-ut`, filter `CameraHandler`) covering transfer completion, back-to-back headers, split/boundary protocol parsing, `PONG` handling, corrupt/partial/oversized headers, stall timeout expiration, command guards, and stream/file-open errors.

## Requirements
Add requirements in the chart below
| Name | Description | Validation |
| -----|-------------|------------|
| CameraHandler-001 | The CameraHandler has a command to take an image. | Manual Test |
| CameraHandler-002 | The CameraHandler has a command to "ping" the camera. | Manual Test |
| CameraHandler-003 | The Camera Handler forwards the commands to the PayloadCom Component. | Manual Test |
| CameraHandler-004 | The Camera Handler receives all image data bytes and saves them to a new file. | Manual Test |

## Change Log
| Date | Description |
|---|---|
|---| Initial Draft |
