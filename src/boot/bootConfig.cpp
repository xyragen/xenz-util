// Copyright (C) 2026 Xyragen
// Proprietary Software
// All Rights Reserved.
//
// Use of this software is permitted only as authorized
// under an applicable license agreement.
//
// Unauthorized copying, modification, or redistribution
// of the source code is prohibited.

#include "bootConfig.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

namespace xenz::boot {
namespace {

namespace fs = std::filesystem;

std::string trim(const std::string& value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::vector<std::string> splitWords(const std::string& line) {
    std::vector<std::string> words;
    std::istringstream stream(line);
    std::string word;
    while (stream >> word)
        words.push_back(word);
    return words;
}

std::string joinWords(const std::vector<std::string>& words) {
    std::string result;
    for (const auto& word : words) {
        if (!result.empty())
            result.push_back(' ');
        result += word;
    }
    return result;
}

bool validName(const std::string& value) {
    if (value.empty())
        return false;
    for (const char c : value) {
        const bool valid = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '+' ||
                           c == '-';
        if (!valid)
            return false;
    }
    return true;
}

std::string stripGenerationMarkers(const std::string& args) {
    std::vector<std::string> kept;
    for (const auto& word : splitWords(args)) {
        if (word.starts_with("xenz.generation="))
            continue;
        kept.push_back(word);
    }
    return joinWords(kept);
}

// Reads kernel arguments from the first linux line in an existing GRUB menu.
// Returns true when a linux line was found, even when it has no arguments.
bool readKernelArgsFromGrub(const fs::path& root, std::string& args) {
    std::ifstream input(root / "boot/grub/grub.cfg");
    if (!input)
        return false;
    std::string line;
    while (std::getline(input, line)) {
        const auto text = trim(line);
        if (text.empty() || text.front() == '#')
            continue;
        const auto words = splitWords(text);
        if (words.size() < 2)
            continue;
        if (words[0] != "linux" && words[0] != "linuxefi" && words[0] != "linux16")
            continue;
        std::vector<std::string> argWords(words.begin() + 2, words.end());
        args = stripGenerationMarkers(joinWords(argWords));
        return true;
    }
    return false;
}

// Derives root= arguments from the root entry in /etc/fstab.
bool readKernelArgsFromFstab(const fs::path& root, std::string& args) {
    std::ifstream input(root / "etc/fstab");
    if (!input)
        return false;
    std::string line;
    while (std::getline(input, line)) {
        const auto text = trim(line);
        if (text.empty() || text.front() == '#')
            continue;
        const auto words = splitWords(text);
        if (words.size() < 2 || words[1] != "/")
            continue;
        const auto& device = words[0];
        if (device.starts_with("/dev/disk/by-uuid/"))
            args = "root=UUID=" + device.substr(std::string("/dev/disk/by-uuid/").size()) + " rw";
        else if (device.starts_with("/dev/disk/by-label/"))
            args = "root=LABEL=" + device.substr(std::string("/dev/disk/by-label/").size()) + " rw";
        else
            args = "root=" + device + " rw";
        return true;
    }
    return false;
}

void writeAtomicFile(const fs::path& path, const std::string& content) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec)
        throw std::runtime_error("cannot create directory for " + path.string() + ": " +
                                 ec.message());
    const auto temporary = path.string() + ".xenz-tmp";
    {
        std::ofstream output(temporary, std::ios::binary);
        if (!output || !output.write(content.data(), static_cast<std::streamsize>(content.size())))
            throw std::runtime_error("cannot write " + path.string());
        output.close();
        if (!output)
            throw std::runtime_error("failed while writing " + path.string());
    }
    fs::rename(temporary, path, ec);
    if (ec) {
        fs::remove(temporary, ec);
        throw std::runtime_error("cannot replace " + path.string() + ": " + ec.message());
    }
}

} // namespace

BootInfo detectBootInfo(const fs::path& root) {
    BootInfo info;
    std::error_code ec;
    if (!fs::exists(root / "boot/vmlinuz-linux", ec))
        return info;
    info.kernelInstalled = true;

    const auto modulesDir = root / "usr/lib/modules";
    std::vector<std::string> releases;
    if (fs::is_directory(modulesDir, ec)) {
        for (const auto& entry : fs::directory_iterator(modulesDir, ec)) {
            std::error_code entryEc;
            if (!entry.is_directory(entryEc) || entryEc)
                continue;
            releases.push_back(entry.path().filename().string());
        }
    }
    std::sort(releases.begin(), releases.end());
    for (auto it = releases.rbegin(); it != releases.rend(); ++it) {
        std::error_code releaseEc;
        if (fs::exists(modulesDir / *it / "vmlinuz", releaseEc)) {
            info.kernelRelease = *it;
            break;
        }
    }
    if (info.kernelRelease.empty() && !releases.empty())
        info.kernelRelease = releases.back();

    if (!readKernelArgsFromGrub(root, info.kernelArgs) &&
        !readKernelArgsFromFstab(root, info.kernelArgs))
        throw std::runtime_error("cannot determine kernel command line for " + root.string() +
                                 ": no GRUB linux entry and no root entry in /etc/fstab");
    return info;
}

void writeBootInfo(const fs::path& generationDir, const BootInfo& info) {
    if (info.kernelRelease.find('\n') != std::string::npos ||
        info.kernelArgs.find('\n') != std::string::npos)
        throw std::runtime_error("invalid generation boot metadata");
    std::error_code ec;
    fs::create_directories(generationDir, ec);
    if (ec)
        throw std::runtime_error("cannot create generation directory: " + ec.message());
    const auto path = generationDir / "boot.env";
    std::ofstream file(path);
    if (!file)
        throw std::runtime_error("cannot write generation boot metadata: " + path.string());
    file << "KERNEL_INSTALLED=" << (info.kernelInstalled ? "1" : "0") << '\n'
         << "KERNEL_RELEASE=" << info.kernelRelease << '\n'
         << "KERNEL_ARGS=" << info.kernelArgs << '\n';
    if (!file)
        throw std::runtime_error("failed while writing generation boot metadata: " + path.string());
}

bool readBootInfo(const fs::path& generationDir, BootInfo& info) {
    std::ifstream file(generationDir / "boot.env");
    if (!file)
        return false;
    info = {};
    bool sawEntry = false;
    std::string line;
    while (std::getline(file, line)) {
        const auto equals = line.find('=');
        if (equals == std::string::npos)
            continue;
        const auto key = line.substr(0, equals);
        const auto value = line.substr(equals + 1);
        sawEntry = true;
        if (key == "KERNEL_INSTALLED")
            info.kernelInstalled = value == "1";
        else if (key == "KERNEL_RELEASE")
            info.kernelRelease = value;
        else if (key == "KERNEL_ARGS")
            info.kernelArgs = value;
    }
    return sawEntry;
}

std::string renderGrubConfig(const std::vector<std::string>& generations,
                             const std::string& current, const BootInfo& info) {
    const auto baseArgs = stripGenerationMarkers(info.kernelArgs);
    std::size_t defaultIndex = 0;
    for (std::size_t i = 0; i < generations.size(); ++i) {
        if (generations[i] == current) {
            defaultIndex = i;
            break;
        }
    }
    std::ostringstream output;
    output << "# Generated by xenz for system generations. Do not edit by hand.\n"
           << "set default=" << defaultIndex << '\n'
           << "set timeout=3\n";
    for (const auto& name : generations) {
        if (!validName(name))
            throw std::runtime_error("invalid generation name: " + name);
        std::string commandLine = baseArgs;
        if (!commandLine.empty())
            commandLine.push_back(' ');
        commandLine += "xenz.generation=" + name;
        output << "\nmenuentry \"XenzmilOS " << name << "\" {\n"
               << "    linux /boot/vmlinuz-linux " << commandLine << '\n'
               << "    initrd /boot/initramfs-linux.img\n"
               << "}\n";
    }
    return output.str();
}

void writeGrubConfig(const fs::path& root, const std::vector<std::string>& generations,
                     const std::string& current, const BootInfo& info) {
    const auto content = renderGrubConfig(generations, current, info);
    writeAtomicFile(root / "boot/grub/grub.cfg", content);
    std::error_code ec;
    const auto efiBootDir = root / "boot/efi/EFI/BOOT";
    if (fs::is_directory(efiBootDir, ec))
        writeAtomicFile(efiBootDir / "grub.cfg", content);
    const auto efiVendorDir = root / "boot/efi/EFI/XenzmilOS";
    if (fs::is_directory(efiVendorDir, ec))
        writeAtomicFile(efiVendorDir / "grub.cfg", content);
}

bool initramfsToolInstalled(const fs::path& root, const std::string& tool) {
    if (!validName(tool))
        return false;
    for (const char* directory : {"usr/bin", "usr/sbin", "bin", "sbin"}) {
        const auto candidate = root / directory / tool;
        if (::access(candidate.c_str(), X_OK) == 0)
            return true;
    }
    return false;
}

std::string initramfsCommand(const std::string& tool, const std::string& kernelRelease) {
    if (!validName(tool))
        throw std::runtime_error("invalid initramfs tool: " + tool);
    if (!validName(kernelRelease))
        throw std::runtime_error("invalid kernel release: " + kernelRelease);
    return tool + " --force --kver '" + kernelRelease + "' /boot/initramfs-linux.img";
}

} // namespace xenz::boot
