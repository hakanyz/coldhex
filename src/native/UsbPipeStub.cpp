// Systems without a USB layer yet (Linux). ColdHex uses probe-rs there.
#include "UsbPipe.h"
#include "DebugProbe.h"

namespace native {

std::vector<ProbeDescription> listAttachedProbes() {
    return {};
}

std::vector<ProbeDescription> listUsbProbes() {
    return {};
}

std::unique_ptr<UsbPipe> openUsbPipe(const ProbeDescription&) {
    throw ProbeError(ProbeError::Kind::Unsupported, "the native probe drivers do not support this system yet");
}

}  // namespace native
