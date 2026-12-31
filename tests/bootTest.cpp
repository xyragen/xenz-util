// Copyright (C) 2026 Xyragen
// Proprietary Software
// All Rights Reserved.
//
// Use of this software is permitted only as authorized
// under an applicable license agreement.
//
// Unauthorized copying, modification, or redistribution
// of the source code is prohibited.

#include "boot/bootConfig.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;

void require(bool condition, const char* message) {
	if (!condition)
		throw std::runtime_error(message);
}

void write(const fs::path& path, const std::string& text) {
	fs::create_directories(path.parent_path());
	std::ofstream file(path);
	if (!file || !(file << text))
		throw std::runtime_error("cannot write test file");
}

std::string read(const fs::path& path) {
	std::ifstream file(path);
	std::ostringstream buffer;
	buffer << file.rdbuf();
	return buffer.str();
}

} // namespace

int main() {
	const auto baseDir = fs::temp_directory_path() /
						 ("xenz-boot-test-" + std::to_string(getpid()));
	std::error_code ec;
	fs::remove_all(baseDir, ec);
	try {
		xenz::boot::BootInfo info;
		info.kernelInstalled = true;
		info.kernelRelease = "7.4.0";
		info.kernelArgs = "root=UUID=1234 rw console=ttyS0 xenz.generation=gen-9";
		const auto menu = xenz::boot::renderGrubConfig({"gen-1", "gen-2"}, "gen-2", info);
		require(menu.find("set default=1") != std::string::npos,
				"default generation index missing");
		require(menu.find("xenz.generation=gen-1") != std::string::npos,
				"first generation marker missing");
		require(menu.find("xenz.generation=gen-2") != std::string::npos,
				"second generation marker missing");
		require(menu.find("xenz.generation=gen-9") == std::string::npos, "old marker kept");
		require(menu.find("linux /boot/vmlinuz-linux root=UUID=1234 rw console=ttyS0 "
						  "xenz.generation=gen-1") != std::string::npos,
				"kernel line incorrect");
		require(menu.find("initrd /boot/initramfs-linux.img") != std::string::npos,
				"initrd line missing");
		const auto defaultFirst =
			xenz::boot::renderGrubConfig({"gen-1", "gen-2"}, "gen-1", info);
		require(defaultFirst.find("set default=0") != std::string::npos,
				"first generation default missing");

		require(xenz::boot::initramfsCommand("dracut", "7.4.0") ==
					"dracut --force --kver '7.4.0' /boot/initramfs-linux.img",
				"initramfs command mismatch");
		bool threw = false;
		try {
			xenz::boot::initramfsCommand("dracut", "7.4.0; rm -rf /");
		} catch (const std::exception&) {
			threw = true;
		}
		require(threw, "unsafe kernel release accepted");
		threw = false;
		try {
			xenz::boot::initramfsCommand("dracut --evil", "7.4.0");
		} catch (const std::exception&) {
			threw = true;
		}
		require(threw, "unsafe initramfs tool accepted");

		const auto emptyInfo = xenz::boot::detectBootInfo(baseDir / "empty-root");
		require(!emptyInfo.kernelInstalled, "empty root reported a kernel");

		const auto grubRoot = baseDir / "grub-root";
		write(grubRoot / "boot/vmlinuz-linux", "kernel\n");
		write(grubRoot / "usr/lib/modules/7.4.0/vmlinuz", "kernel\n");
		write(grubRoot / "boot/grub/grub.cfg",
			  "set default=0\n"
			  "menuentry \"XenzmilOS\" {\n"
			  "    linux /boot/vmlinuz-linux root=UUID=abcd rw xenz.generation=gen-1\n"
			  "    initrd /boot/initramfs-linux.img\n"
			  "}\n");
		const auto grubInfo = xenz::boot::detectBootInfo(grubRoot);
		require(grubInfo.kernelInstalled, "kernel not detected");
		require(grubInfo.kernelRelease == "7.4.0", "kernel release mismatch");
		require(grubInfo.kernelArgs == "root=UUID=abcd rw", "kernel args mismatch");

		const auto generationDir = baseDir / "gen-1";
		xenz::boot::writeBootInfo(generationDir, grubInfo);
		xenz::boot::BootInfo loaded;
		require(xenz::boot::readBootInfo(generationDir, loaded), "boot info not read");
		require(loaded.kernelInstalled && loaded.kernelRelease == "7.4.0" &&
					loaded.kernelArgs == "root=UUID=abcd rw",
				"boot info roundtrip mismatch");

		const auto efiDir = grubRoot / "boot/efi/EFI/BOOT";
		write(efiDir / "grub.cfg", "old\n");
		xenz::boot::writeGrubConfig(grubRoot, {"gen-1", "gen-2"}, "gen-1", grubInfo);
		const auto written = read(grubRoot / "boot/grub/grub.cfg");
		require(written.find("xenz.generation=gen-1") != std::string::npos &&
					written.find("xenz.generation=gen-2") != std::string::npos,
				"grub config did not include generation entries");
		require(read(efiDir / "grub.cfg") == written, "EFI grub copy was not updated");
		const auto noEfiRoot = baseDir / "no-efi-root";
		xenz::boot::writeGrubConfig(noEfiRoot, {"gen-1"}, "gen-1", grubInfo);
		require(!fs::exists(noEfiRoot / "boot/efi"),
				"EFI directory was created without an ESP");

		const auto fstabRoot = baseDir / "fstab-root";
		write(fstabRoot / "boot/vmlinuz-linux", "kernel\n");
		write(fstabRoot / "usr/lib/modules/7.4.0/vmlinuz", "kernel\n");
		write(fstabRoot / "etc/fstab", "/dev/disk/by-uuid/9999 / ext4 defaults 0 1\n");
		const auto fstabInfo = xenz::boot::detectBootInfo(fstabRoot);
		require(fstabInfo.kernelArgs == "root=UUID=9999 rw", "fstab kernel args mismatch");

		const auto badRoot = baseDir / "bad-root";
		write(badRoot / "boot/vmlinuz-linux", "kernel\n");
		threw = false;
		try {
			xenz::boot::detectBootInfo(badRoot);
		} catch (const std::exception&) {
			threw = true;
		}
		require(threw, "kernel without command line source accepted");

		require(!xenz::boot::initramfsToolInstalled(grubRoot, "dracut"),
				"missing tool reported installed");
		write(grubRoot / "usr/bin/dracut", "#!/bin/sh\nexit 0\n");
		require(::chmod((grubRoot / "usr/bin/dracut").c_str(), 0755) == 0,
				"cannot mark fake dracut executable");
		require(xenz::boot::initramfsToolInstalled(grubRoot, "dracut"),
				"installed tool not found");
		require(!xenz::boot::initramfsToolInstalled(grubRoot, "../dracut"),
				"traversal tool accepted");

		fs::remove_all(baseDir, ec);
		std::cout << "boot tests passed\n";
		return EXIT_SUCCESS;
	} catch (const std::exception& error) {
		fs::remove_all(baseDir, ec);
		std::cerr << error.what() << '\n';
		return EXIT_FAILURE;
	}
}
