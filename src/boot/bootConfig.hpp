// Copyright (C) 2026 Xyragen
// Proprietary Software
// All Rights Reserved.
//
// Use of this software is permitted only as authorized
// under an applicable license agreement.
//
// Unauthorized copying, modification, or redistribution
// of the source code is prohibited.

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace xenz::boot {

// Boot metadata of one generation: whether a kernel is installed in the target
// root, its module release, and the base kernel command line arguments with
// any xenz.generation marker removed.
struct BootInfo {
    bool kernelInstalled = false;
    std::string kernelRelease;
    std::string kernelArgs;
};

// Finds the installed kernel and base kernel command line arguments for a
// target root. Base arguments come from the existing GRUB linux line or from
// the root entry in /etc/fstab. Returns kernelInstalled = false when
// /boot/vmlinuz-linux is absent. Throws when the kernel exists but no base
// command line can be found.
BootInfo detectBootInfo(const std::filesystem::path& root);

// Stores and loads generation boot metadata in <generationDir>/boot.env.
void writeBootInfo(const std::filesystem::path& generationDir, const BootInfo& info);
bool readBootInfo(const std::filesystem::path& generationDir, BootInfo& info);

// Renders a GRUB menu with one entry per generation. Each kernel command line
// carries an xenz.generation=<name> marker and the current generation is the
// default entry.
std::string renderGrubConfig(const std::vector<std::string>& generations,
                             const std::string& current, const BootInfo& info);

// Writes /boot/grub/grub.cfg and updates the EFI menu copy when its directory
// exists under /boot/efi/EFI.
void writeGrubConfig(const std::filesystem::path& root,
                     const std::vector<std::string>& generations,
                     const std::string& current, const BootInfo& info);

// Returns whether the configured initramfs tool exists and is executable in
// the target root.
bool initramfsToolInstalled(const std::filesystem::path& root, const std::string& tool);

// Builds the initramfs generator command that runs inside the target root.
// Validates the tool name and kernel release before using them in shell text.
std::string initramfsCommand(const std::string& tool, const std::string& kernelRelease);

} // namespace xenz::boot
