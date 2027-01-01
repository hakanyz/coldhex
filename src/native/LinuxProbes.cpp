#include "LinuxProbes.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace native {
namespace {

constexpr uint8_t kClassHid = 0x03;
constexpr uint8_t kClassVendor = 0xFF;

std::string textOf(const FileTree& files, const std::string& file) {
    std::string text = files.read(file);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
    return text;
}

bool saysCmsisDap(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return text.find("CMSIS-DAP") != std::string::npos;
}

// One interface of a USB device, from its descriptors. The order of the endpoints matters: the
// first bulk endpoint of each direction carries the commands, a second IN endpoint is SWO.
struct Interface {
    uint8_t number = 0;
    uint8_t deviceClass = 0;
    uint8_t in = 0;
    uint8_t out = 0;
    uint16_t inSize = 0;
    uint16_t outSize = 0;
};

// Reads the first configuration. Each descriptor starts with its length and its type.
std::vector<Interface> readInterfaces(const std::string& raw) {
    constexpr uint8_t kConfiguration = 2, kInterface = 4, kEndpoint = 5;
    const auto byte = [&](size_t at) { return uint8_t(raw[at]); };
    std::vector<Interface> interfaces;
    int configurations = 0;
    bool wanted = false;  // other settings of the same interface are skipped
    for (size_t at = 0; at + 2 <= raw.size();) {
        const size_t length = byte(at);
        if (length < 2 || at + length > raw.size()) break;
        const uint8_t type = byte(at + 1);
        if (type == kConfiguration && ++configurations > 1) break;
        if (type == kInterface && length >= 9) {
            wanted = byte(at + 3) == 0;
            if (wanted) {
                Interface one;
                one.number = byte(at + 2);
                one.deviceClass = byte(at + 5);
                interfaces.push_back(one);
            }
        } else if (type == kEndpoint && length >= 7 && wanted && (byte(at + 3) & 0x03) == 2) {
            const uint8_t address = byte(at + 2);
            const uint16_t size = uint16_t((byte(at + 4) | byte(at + 5) << 8) & 0x07FF);
            Interface& last = interfaces.back();
            if ((address & 0x80) && last.in == 0) {
                last.in = address;
                last.inSize = size;
            } else if (!(address & 0x80) && last.out == 0) {
                last.out = address;
                last.outSize = size;
            }
        }
        at += length;
    }
    return interfaces;
}

// The sizes of the input and the output report in bytes, from the HID report descriptor.
void readReportSizes(const std::string& raw, uint16_t& in, uint16_t& out) {
    uint32_t bits = 0, count = 0, inBits = 0, outBits = 0;
    for (size_t at = 0; at < raw.size();) {
        const uint8_t item = uint8_t(raw[at]);
        if (item == 0xFE) break;  // a "long item", which no device uses
        const size_t size = (item & 0x03) == 3 ? 4 : (item & 0x03);
        if (at + 1 + size > raw.size()) break;
        uint32_t value = 0;
        for (size_t i = 0; i < size; ++i) value |= uint32_t(uint8_t(raw[at + 1 + i])) << (8 * i);
        switch (item & 0xFC) {
        case 0x74: bits = value; break;
        case 0x94: count = value; break;
        case 0x80: inBits += bits * count; break;
        case 0x90: outBits += bits * count; break;
        default: break;
        }
        at += 1 + size;
    }
    in = uint16_t(std::min<uint32_t>(inBits / 8, 0xFFFF));
    out = uint16_t(std::min<uint32_t>(outBits / 8, 0xFFFF));
}

// A HID interface has a folder like "0003:0D28:0204.0001" with hidraw/hidraw3 in it.
std::string hidPath(const FileTree& files, const std::string& folder) {
    for (const std::string& entry : files.list(folder)) {
        if (entry.rfind("0003:", 0) != 0) continue;
        for (const std::string& node : files.list(folder + "/" + entry + "/hidraw")) {
            if (node.rfind("hidraw", 0) != 0) continue;
            LinuxProbePath path;
            path.file = "/dev/" + node;
            readReportSizes(files.read(folder + "/" + entry + "/report_descriptor"), path.inSize, path.outSize);
            if (path.inSize != 0 && path.outSize != 0) return path.toText();
        }
    }
    return {};
}

std::string bulkPath(const FileTree& files, const std::string& device, const Interface& one) {
    const int bus = std::atoi(textOf(files, device + "/busnum").c_str());
    const int number = std::atoi(textOf(files, device + "/devnum").c_str());
    if (bus <= 0 || number <= 0 || one.in == 0 || one.out == 0) return {};
    char file[48];
    std::snprintf(file, sizeof(file), "/dev/bus/usb/%03d/%03d", bus, number);
    LinuxProbePath path;
    path.file = file;
    path.interface = one.number;
    path.in = one.in;
    path.out = one.out;
    path.inSize = one.inSize;
    path.outSize = one.outSize;
    return path.toText();
}

}  // namespace

std::string LinuxProbePath::toText() const {
    char numbers[64];
    std::snprintf(numbers, sizeof(numbers), "|%u|%u|%u|%u|%u", unsigned(interface), unsigned(in), unsigned(out),
                  unsigned(inSize), unsigned(outSize));
    return file + numbers;
}

LinuxProbePath LinuxProbePath::fromText(const std::string& text) {
    const size_t bar = text.find('|');
    unsigned n[5] = {};
    if (bar == std::string::npos
        || std::sscanf(text.c_str() + bar, "|%u|%u|%u|%u|%u", &n[0], &n[1], &n[2], &n[3], &n[4]) != 5) return {};
    LinuxProbePath path;
    path.file = text.substr(0, bar);
    path.interface = uint8_t(n[0]);
    path.in = uint8_t(n[1]);
    path.out = uint8_t(n[2]);
    path.inSize = uint16_t(n[3]);
    path.outSize = uint16_t(n[4]);
    return path;
}

std::vector<ProbeDescription> findLinuxProbes(const FileTree& files, const std::string& root) {
    std::vector<ProbeDescription> probes;
    for (const std::string& entry : files.list(root)) {
        // "1-2" is a device, "1-2:1.0" one of its interfaces.
        if (entry.find(':') != std::string::npos) continue;
        const std::string device = root + "/" + entry;
        const std::string vendor = textOf(files, device + "/idVendor");
        const std::string product = textOf(files, device + "/idProduct");
        if (vendor.empty() || product.empty()) continue;

        ProbeDescription probe;
        probe.vendorId = uint16_t(std::strtoul(vendor.c_str(), nullptr, 16));
        probe.productId = uint16_t(std::strtoul(product.c_str(), nullptr, 16));
        probe.serial = textOf(files, device + "/serial");
        probe.name = textOf(files, device + "/product");
        if (probe.vendorId == 0x1366) {
            probe.family = ProbeFamily::JLink;
            probes.push_back(probe);
            continue;
        }

        const std::string configuration = textOf(files, device + "/bConfigurationValue");
        const std::vector<Interface> interfaces = readInterfaces(files.read(device + "/descriptors"));
        if (isStLink(probe.vendorId, probe.productId)) {
            probe.family = ProbeFamily::StLink;
            for (const Interface& one : interfaces) {
                if (one.deviceClass == kClassVendor && probe.path.empty()) probe.path = bulkPath(files, device, one);
            }
            probes.push_back(probe);
            continue;
        }

        // The CMSIS-DAP standard asks for this text in the name of the interface; older probes have
        // it only in the name of the device. Many offer both versions; v2 is the faster one.
        probe.family = ProbeFamily::CmsisDap;
        bool found = false;
        std::string v1;
        for (const Interface& one : interfaces) {
            const std::string folder = device + ":" + configuration + "." + std::to_string(one.number);
            const std::string name = textOf(files, folder + "/interface");
            if (!saysCmsisDap(name) && !(saysCmsisDap(probe.name) && (name.empty() || one.deviceClass == kClassHid))) continue;
            if (one.deviceClass == kClassVendor) {
                found = true;
                if (probe.path.empty()) probe.path = bulkPath(files, device, one);
            } else if (one.deviceClass == kClassHid) {
                found = true;
                if (v1.empty()) v1 = hidPath(files, folder);
            }
            if (probe.name.empty()) probe.name = name;
        }
        if (!found) continue;
        if (probe.path.empty()) {
            probe.path = v1;
            probe.hid = true;
        }
        probes.push_back(probe);
    }
    return probes;
}

}  // namespace native
