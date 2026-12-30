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

enum class ProbeFamily { StLink, CmsisDap, JLink };

// A probe that is plugged in.
struct ProbeDescription {
    ProbeFamily family = ProbeFamily::StLink;
    uint16_t vendorId = 0;
    uint16_t productId = 0;
    std::string serial;  // may be empty
    std::string name;    // what the device calls itself
    std::string path;    // for openUsbPipe(); empty when this program cannot use the probe directly
    std::string driver;  // what the system uses for it, for example "WINUSB"; may be empty
    bool hid = false;    // CMSIS-DAP v1, which works over USB HID and is not supported yet
};

// Every debug probe the system sees, also those without a usable driver. Windows only so far;
// other systems give an empty list.
std::vector<ProbeDescription> listAttachedProbes();

// Only those that openUsbPipe() can open. J-Links are never among them: SEGGER's software is
// needed for these.
std::vector<ProbeDescription> listUsbProbes();

// Throws ProbeError when the device cannot be opened, for example because another program has it.
std::unique_ptr<UsbPipe> openUsbPipe(const ProbeDescription& probe);

}  // namespace native
