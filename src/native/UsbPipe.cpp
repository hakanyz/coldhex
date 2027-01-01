// What does not depend on the system.
#include "UsbPipe.h"

#include <algorithm>

namespace native {

bool isStLink(uint16_t vendorId, uint16_t productId) {
    if (vendorId != 0x0483) return false;
    switch (productId) {
    case 0x3744: case 0x3748: case 0x374A: case 0x374B: case 0x374D: case 0x374E: case 0x374F:
    case 0x3742: case 0x3752: case 0x3753: case 0x3754: case 0x3755: case 0x3757: return true;
    default: return false;
    }
}

std::vector<ProbeDescription> listUsbProbes() {
    std::vector<ProbeDescription> probes = listAttachedProbes();
    probes.erase(std::remove_if(probes.begin(), probes.end(), [](const ProbeDescription& p) { return p.path.empty(); }), probes.end());
    return probes;
}

}  // namespace native
