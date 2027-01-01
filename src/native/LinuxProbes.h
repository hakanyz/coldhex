#pragma once

#include "UsbPipe.h"

#include <cstdint>
#include <string>
#include <vector>

// Finds debug probes in what Linux shows under /sys. This part only reads files, so it is built and
// tested on every system; UsbPipeLinux.cpp does the talking.
namespace native {

// The files it reads. An interface, because the tests bring their own.
class FileTree {
public:
    virtual ~FileTree() = default;
    virtual std::vector<std::string> list(const std::string& folder) const = 0;  // names, empty when missing
    virtual std::string read(const std::string& file) const = 0;                 // empty when missing
};

// How to reach a probe. Travels as text in ProbeDescription::path.
struct LinuxProbePath {
    std::string file;       // "/dev/bus/usb/001/005" or "/dev/hidraw3"
    uint8_t interface = 0;  // for USB bulk
    uint8_t in = 0;         // endpoint addresses
    uint8_t out = 0;
    uint16_t inSize = 0;    // size of a USB packet, or of a HID report
    uint16_t outSize = 0;

    std::string toText() const;
    static LinuxProbePath fromText(const std::string& text);  // `file` is empty when the text makes no sense
};

std::vector<ProbeDescription> findLinuxProbes(const FileTree& files, const std::string& root = "/sys/bus/usb/devices");

}  // namespace native
