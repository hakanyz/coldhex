// USB access on Linux through what the kernel offers itself: /dev/bus/usb for ST-Link and CMSIS-DAP
// v2, /dev/hidraw for CMSIS-DAP v1. No library is needed. The user needs permission for these files;
// packaging/linux/69-coldhex.rules gives it.
#include "DebugProbe.h"
#include "LinuxProbes.h"
#include "UsbPipe.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iterator>

namespace native {
namespace {

constexpr int kTimeoutMs = 3000;
constexpr int kDrainTimeoutMs = 20;

[[noreturn]] void usbError(const std::string& what) {
    const int code = errno;
    std::string text = what + " (" + std::strerror(code) + ")";
    if (code == EACCES || code == EPERM) {
        text += ": your user may not use it. Install ColdHex's udev rules (the .deb package does this) and plug the probe in again";
    }
    if (code == EBUSY) text += ": another program is using the probe";
    if (code == ETIMEDOUT) text += ": the probe did not answer in time";
    if (code == ENODEV || code == ENOENT) text += ": the probe was unplugged";
    throw ProbeError(ProbeError::Kind::Usb, text);
}

// A file that closes itself.
class OpenFile {
public:
    explicit OpenFile(const std::string& path) : m_file(open(path.c_str(), O_RDWR | O_CLOEXEC)) {
        if (m_file < 0) usbError("cannot open the probe");
    }
    ~OpenFile() { close(m_file); }
    OpenFile(const OpenFile&) = delete;
    OpenFile& operator=(const OpenFile&) = delete;
    int get() const { return m_file; }

private:
    int m_file;
};

class BulkPipe : public UsbPipe {
public:
    explicit BulkPipe(const LinuxProbePath& path) : m_path(path), m_file(path.file) {
        unsigned number = m_path.interface;
        if (ioctl(m_file.get(), USBDEVFS_CLAIMINTERFACE, &number) < 0) usbError("cannot use the probe");
        // A program that was killed in the middle of a command leaves its answer behind.
        std::vector<uint8_t> rest(1024);
        for (int i = 0; i < 16 && transfer(m_path.in, rest.data(), rest.size(), kDrainTimeoutMs) >= 0; ++i) {}
    }

    ~BulkPipe() override {
        unsigned number = m_path.interface;
        ioctl(m_file.get(), USBDEVFS_RELEASEINTERFACE, &number);
    }

    void write(const uint8_t* data, size_t size) override {
        const int done = transfer(m_path.out, const_cast<uint8_t*>(data), size, kTimeoutMs);
        if (done < 0) usbError("sending to the probe failed");
        if (size_t(done) != size) throw ProbeError(ProbeError::Kind::Usb, "the probe took only a part of the data");
    }

    // The kernel takes it for an error when a packet is larger than the buffer, so there has to be
    // room for whole packets.
    size_t read(uint8_t* data, size_t size) override {
        const size_t packet = std::max<size_t>(m_path.inSize, 1);
        m_buffer.resize((size + packet - 1) / packet * packet);
        const int done = transfer(m_path.in, m_buffer.data(), m_buffer.size(), kTimeoutMs);
        if (done < 0) usbError("reading from the probe failed");
        const size_t count = std::min(size, size_t(done));
        std::copy_n(m_buffer.begin(), count, data);
        return count;
    }

private:
    int transfer(uint8_t endpoint, uint8_t* data, size_t size, int timeoutMs) {
        usbdevfs_bulktransfer request = {};
        request.ep = endpoint;
        request.len = unsigned(size);
        request.timeout = unsigned(timeoutMs);
        request.data = data;
        for (;;) {
            const int done = ioctl(m_file.get(), USBDEVFS_BULK, &request);
            if (done >= 0 || errno != EINTR) return done;
        }
    }

    LinuxProbePath m_path;
    OpenFile m_file;
    std::vector<uint8_t> m_buffer;
};

// CMSIS-DAP v1: every message is one HID report of a fixed size. The number of the report goes in
// front of what is written; it is 0 because these probes have only one.
class HidPipe : public UsbPipe {
public:
    explicit HidPipe(const LinuxProbePath& path) : m_file(path.file), m_input(path.inSize), m_output(size_t(path.outSize) + 1) {
        // Answers meant for a program that was killed.
        for (int i = 0; i < 64 && hasReport(0); ++i) {
            if (::read(m_file.get(), m_input.data(), m_input.size()) <= 0) break;
        }
    }

    size_t largestMessage() const override { return std::min(m_input.size(), m_output.size() - 1); }

    void write(const uint8_t* data, size_t size) override {
        if (size > m_output.size() - 1) throw ProbeError(ProbeError::Kind::Usb, "the message is too long for the probe");
        std::fill(m_output.begin(), m_output.end(), uint8_t(0));
        std::copy(data, data + size, m_output.begin() + 1);
        ssize_t done;
        do {
            done = ::write(m_file.get(), m_output.data(), m_output.size());
        } while (done < 0 && errno == EINTR);
        if (done < 0) usbError("sending to the probe failed");
    }

    // The report is always complete; what follows the answer in it is padding.
    size_t read(uint8_t* data, size_t size) override {
        if (!hasReport(kTimeoutMs)) {
            errno = ETIMEDOUT;
            usbError("reading from the probe failed");
        }
        const ssize_t got = ::read(m_file.get(), m_input.data(), m_input.size());
        if (got < 0) usbError("reading from the probe failed");
        const size_t count = std::min(size, size_t(got));
        std::copy_n(m_input.begin(), count, data);
        return count;
    }

private:
    bool hasReport(int timeoutMs) {
        pollfd wanted = {m_file.get(), POLLIN, 0};
        for (;;) {
            const int ready = poll(&wanted, 1, timeoutMs);
            if (ready < 0 && errno == EINTR) continue;
            if (ready < 0) usbError("waiting for the probe failed");
            return ready > 0;  // also when the probe is gone: reading says so
        }
    }

    OpenFile m_file;
    std::vector<uint8_t> m_input;
    std::vector<uint8_t> m_output;
};

class SystemFiles : public FileTree {
public:
    std::vector<std::string> list(const std::string& folder) const override {
        std::vector<std::string> names;
        DIR* dir = opendir(folder.c_str());
        if (!dir) return names;
        while (const dirent* entry = readdir(dir)) {
            if (entry->d_name[0] != '.') names.push_back(entry->d_name);
        }
        closedir(dir);
        std::sort(names.begin(), names.end());
        return names;
    }

    std::string read(const std::string& file) const override {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
};

}  // namespace

std::vector<ProbeDescription> listAttachedProbes() {
    std::vector<ProbeDescription> probes = findLinuxProbes(SystemFiles());
    for (ProbeDescription& probe : probes) {
        if (probe.path.empty()) continue;
        probe.forbidden = access(LinuxProbePath::fromText(probe.path).file.c_str(), R_OK | W_OK) != 0;
    }
    return probes;
}

std::unique_ptr<UsbPipe> openUsbPipe(const ProbeDescription& probe) {
    const LinuxProbePath path = LinuxProbePath::fromText(probe.path);
    if (path.file.empty()) throw ProbeError(ProbeError::Kind::Usb, "the probe has no usable USB connection");
    if (probe.hid) return std::make_unique<HidPipe>(path);
    return std::make_unique<BulkPipe>(path);
}

}  // namespace native
