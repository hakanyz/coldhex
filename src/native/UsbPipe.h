#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace native {

// A pair of USB bulk endpoints. An interface, so that the drivers can be tested without hardware.
class UsbPipe {
public:
    virtual ~UsbPipe() = default;
    virtual void write(const uint8_t* data, size_t size) = 0;
    // Reads one transfer of at most `size` bytes and returns how many arrived.
    virtual size_t read(uint8_t* data, size_t size) = 0;
};

enum class ProbeFamily { StLink, CmsisDap };

// A probe that is plugged in and has a driver ColdHex can use.
struct ProbeDescription {
    ProbeFamily family = ProbeFamily::StLink;
    uint16_t vendorId = 0;
    uint16_t productId = 0;
    std::string serial;  // may be empty
    std::string name;    // what the device calls itself
    std::string path;    // for openUsbPipe()
};

// Windows: devices with the WinUSB driver. Other systems are not supported yet (empty list).
std::vector<ProbeDescription> listUsbProbes();

// Throws ProbeError when the device cannot be opened, for example because another program has it.
std::unique_ptr<UsbPipe> openUsbPipe(const ProbeDescription& probe);

}  // namespace native
