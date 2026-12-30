// Copyright (C) 2026 Xyragen
// Proprietary Software
// All Rights Reserved.
//
// Use of this software is permitted only as authorized
// under an applicable license agreement.
//
// Unauthorized copying, modification, or redistribution
// of the source code is prohibited.

#include "cli/cli.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

void write(const std::filesystem::path& path, const std::string& text) {
	std::ofstream file(path);
	if (!file || !(file << text))
		throw std::runtime_error("cannot write test file");
}

int runGit(const std::string& arguments) {
	const int status = std::system(arguments.c_str());
	if (status != 0)
		throw std::runtime_error("git command failed: " + arguments);
	return status;
}

} // namespace

int main() {
	const auto baseDir = std::filesystem::temp_directory_path() /
						 ("xenz-cli-test-" + std::to_string(getpid()));
	const auto indexPath = baseDir / "index.yml";
	const auto genDir = baseDir / "generations";
	const auto installRoot = baseDir / "root";
	const auto upstreamDir = baseDir / "upstream";
	const auto packageDir = installRoot / "var/db/xenz/pkgs/sys-apps/demo";
	const auto installIndexPath = installRoot / "var/db/xenz/index/index.yml";
	const auto installedFile = installRoot / "usr/share/demo/file.txt";
	const auto installedLink = installRoot / "usr/share/demo/link.txt";

	std::error_code ec;
	std::filesystem::remove_all(baseDir, ec);
	std::filesystem::create_directories(genDir);
	std::filesystem::create_directories(packageDir);
	std::filesystem::create_directories(installIndexPath.parent_path());
	setenv("XENZ_GEN_DIR", genDir.c_str(), 1);

	try {
		write(indexPath,
			  "schema: 2\n"
			  "packages:\n"
			  "  - category: \"drivers\"\n"
			  "    name: \"wayland-nvidia\"\n"
			  "    version: \"560.12\"\n"
			  "    description: \"NVIDIA Wayland driver\"\n"
			  "    upstream_commit: \"0123456789abcdef0123456789abcdef01234567\"\n"
			  "    build_dependencies: []\n"
			  "    runtime_dependencies: []\n");

		// --- pkg --search ---
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run(
				{"pkg", "--search", "nvidia", "--index-file", indexPath.string()}, output, errors);
			if (status != 0 || output.str().find("drivers/wayland-nvidia\t560.12") ==
								   std::string::npos)
				throw std::runtime_error("package search command failed: " + errors.str());
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			if (xenz::cli::run({"pkg", "--search"}, output, errors) != 2)
				throw std::runtime_error("missing query was not a usage error");
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			if (xenz::cli::run({"pkg", "--search", "nvidia", "--index-file", "/missing/index.yml"},
							   output, errors) != 1)
				throw std::runtime_error("missing index was not a runtime error");
		}

		// --- pkg --install / --remove validation ---
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run(
				{"pkg", "--install", "nonexistent/pkg", "--root", installRoot.string()}, output,
				errors);
			if (status != 1)
				throw std::runtime_error("install missing package was not a runtime error");
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"pkg", "--install", "invalidid"}, output, errors);
			if (status != 2)
				throw std::runtime_error("install invalid id was not a usage error");
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run(
				{"pkg", "--remove", "nonexistent/pkg", "--root", installRoot.string()}, output,
				errors);
			if (status != 1)
				throw std::runtime_error("remove missing package was not a runtime error");
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"pkg", "--remove", "invalidid"}, output, errors);
			if (status != 2)
				throw std::runtime_error("remove invalid id was not a usage error");
		}

#ifdef XENZ_PACKAGEPATCH_DIR
		// --- pkg --install / --remove end to end ---
		{
			std::filesystem::create_directories(upstreamDir);
			write(upstreamDir / "README", "demo\n");
			runGit("git init -q --template= " + upstreamDir.string());
			runGit("git -C " + upstreamDir.string() +
				   " add -A && git -C " + upstreamDir.string() +
				   " -c user.name=Test -c user.email=test@example.com commit -q -m initial");
			std::string commit;
			{
				const auto commitFile = baseDir / "commit.txt";
				runGit("git -C " + upstreamDir.string() + " rev-parse HEAD > " + commitFile.string());
				std::ifstream input(commitFile);
				std::getline(input, commit);
			}
			write(packageDir / "pkg_config.yml",
				  "name: demo\n"
				  "version: \"1.0.0\"\n"
				  "release: \"1\"\n"
				  "description: demo package\n"
				  "upstream:\n"
				  "  url: " + upstreamDir.string() + "\n"
				  "  type: git\n"
				  "  commit: " + commit + "\n"
				  "overlay:\n"
				  "  target_version: \"1.0.0\"\n"
				  "  target_commit: " + commit + "\n"
				  "  patches: []\n"
				  "  strip_paths: []\n"
				  "build:\n"
				  "  env: {}\n"
				  "  workdir: .\n"
				  "  steps: []\n"
				  "  install_steps:\n"
				  "    - mkdir -p \"$DESTDIR/usr/share/demo\" && echo \"$CFLAGS\" > "
				  "\"$DESTDIR/usr/share/demo/file.txt\" && ln -s file.txt "
				  "\"$DESTDIR/usr/share/demo/link.txt\"\n");
			write(installIndexPath,
				  "schema: 2\n"
				  "packages:\n"
				  "  - category: \"sys-apps\"\n"
				  "    name: \"demo\"\n"
				  "    version: \"1.0.0\"\n"
				  "    description: demo package\n"
				  "    upstream_commit: " + commit + "\n"
				  "    build_dependencies: [\"sys-devel/toolchain\"]\n"
				  "    runtime_dependencies: []\n");
			const auto providedDir = installRoot / "var/db/xenz/provided/sys-devel";
			std::filesystem::create_directories(providedDir);
			write(providedDir / "toolchain", "provided by build environment\n");
			const auto buildConfig = baseDir / "xenzmil.conf";
			write(buildConfig,
				  "[system]\n"
				  "init = \"openrc\"\n"
				  "[toolchain]\n"
				  "cc = \"gcc\"\n"
				  "cxx = \"g++\"\n"
				  "linker = \"ld\"\n"
				  "cflags = \"-O2\"\n"
				  "jobs = 1\n");
			setenv("XENZ_CONFIG", buildConfig.c_str(), 1);

			const char* oldPath = std::getenv("PATH");
			const std::string newPath = std::string(XENZ_PACKAGEPATCH_DIR) + ":" +
										(oldPath ? oldPath : "");
			setenv("PATH", newPath.c_str(), 1);

			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run(
				{"pkg", "--install", "sys-apps/demo", "--root=" + installRoot.string()}, output,
				errors);
			if (status != 0)
				throw std::runtime_error("package install failed: " + errors.str());
			if (!std::filesystem::exists(installedFile))
				throw std::runtime_error("package install did not create installed file");
			if (!std::filesystem::is_symlink(installedLink) ||
				std::filesystem::read_symlink(installedLink) != "file.txt")
				throw std::runtime_error("package install did not preserve symlink");
			{
				std::ifstream installedContent(installedFile);
				std::string line;
				std::getline(installedContent, line);
				if (line != "-O2")
					throw std::runtime_error("package install ignored CFLAGS");
			}

			// --- config --rebuild rebuilds installed package with new flags ---
			setenv("XENZ_ROOT", installRoot.c_str(), 1);
			write(buildConfig,
				  "[system]\n"
				  "init = \"openrc\"\n"
				  "[toolchain]\n"
				  "cc = \"gcc\"\n"
				  "cxx = \"g++\"\n"
				  "linker = \"ld\"\n"
				  "cflags = \"-O3\"\n"
				  "jobs = 1\n");
			{
				std::ostringstream rebuildOutput;
				std::ostringstream rebuildErrors;
				const int rebuildStatus = xenz::cli::run(
					{"config", "--rebuild", "--rebuild-specific-package=sys-apps/demo"},
					rebuildOutput, rebuildErrors);
				if (rebuildStatus != 0)
					throw std::runtime_error("config --rebuild failed: " + rebuildErrors.str());
				std::ifstream installedContent(installedFile);
				std::string line;
				std::getline(installedContent, line);
				if (line != "-O3")
					throw std::runtime_error("config --rebuild did not rebuild package with new CFLAGS");
				std::ifstream envFile(installRoot / "etc/xenzmil/build.env");
				std::ostringstream envContents;
				envContents << envFile.rdbuf();
				if (envContents.str().find("CFLAGS=-O3") == std::string::npos)
					throw std::runtime_error("config --rebuild did not write build.env");
				if (!std::filesystem::exists(installRoot /
										   "var/db/xenz/build-env/sys-apps/demo"))
					throw std::runtime_error("config --rebuild did not keep build env snapshot");
			}
			if (oldPath)
				setenv("PATH", oldPath, 1);
			unsetenv("XENZ_ROOT");
			unsetenv("XENZ_CONFIG");

			{
				std::ostringstream againOutput;
				std::ostringstream againErrors;
				const int againStatus = xenz::cli::run(
					{"pkg", "--install", "sys-apps/demo", "--root", installRoot.string()},
					againOutput, againErrors);
				if (againStatus != 0)
					throw std::runtime_error("repeated package install failed: " + againErrors.str());
				if (againOutput.str().find("already installed") == std::string::npos)
					throw std::runtime_error("repeated package install was not skipped");
			}
			{
				std::ostringstream removeOutput;
				std::ostringstream removeErrors;
				const int removeStatus = xenz::cli::run(
					{"pkg", "--remove", "sys-apps/demo", "--root", installRoot.string()},
					removeOutput, removeErrors);
				if (removeStatus != 0)
					throw std::runtime_error("package remove failed: " + removeErrors.str());
				if (std::filesystem::exists(installedFile) ||
					std::filesystem::exists(installedLink))
					throw std::runtime_error("package remove did not delete installed files");
				if (std::filesystem::exists(installRoot /
											"var/db/xenz/build-env/sys-apps/demo"))
					throw std::runtime_error("package remove did not delete build env snapshot");
			}
		}
#endif

		// --- config --rebuild ---
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"config", "--rebuild"}, output, errors);
			if (status != 1)
				throw std::runtime_error("rebuild missing config was not a runtime error");
		}

		// --- gen --list ---
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"gen", "--list"}, output, errors);
			if (status != 0)
				throw std::runtime_error("gen --list failed");
		}

		// --- gen --rollback validation ---
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"gen", "--rollback", "1"}, output, errors);
			if (status != 1)
				throw std::runtime_error("gen --rollback missing generation was not a runtime error");
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"gen", "--rollback"}, output, errors);
			if (status != 2)
				throw std::runtime_error("gen --rollback missing N was not a usage error");
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"gen", "--rollback", "abc"}, output, errors);
			if (status != 2)
				throw std::runtime_error("gen --rollback invalid N was not a usage error");
		}

		// --- gen --rollback with generations ---
		std::filesystem::create_directories(genDir / "gen-1");
		std::filesystem::create_directories(genDir / "gen-2");
		write(genDir / "gen-1/marker", "one\n");
		write(genDir / "gen-2/marker", "two\n");
		const auto activeDir = genDir / "active";
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"gen", "--rollback", "1", "--soft"}, output, errors);
			if (status != 0)
				throw std::runtime_error("gen --rollback soft failed: " + errors.str());
			if (output.str().find("gen-1") == std::string::npos)
				throw std::runtime_error("gen --rollback did not mention target generation");
			if (!std::filesystem::exists(activeDir / "marker"))
				throw std::runtime_error("soft rollback did not create active directory");
			if (!std::filesystem::exists(genDir / "gen-2"))
				throw std::runtime_error("soft rollback deleted a newer generation");
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"gen", "--rollback", "1", "--hard"}, output, errors);
			if (status != 0)
				throw std::runtime_error("gen --rollback hard failed: " + errors.str());
			if (output.str().find("gen-1") == std::string::npos)
				throw std::runtime_error("gen --rollback hard did not mention target generation");
			if (!std::filesystem::exists(activeDir))
				throw std::runtime_error("gen --rollback hard did not create active directory");
			if (std::filesystem::exists(genDir / "gen-2"))
				throw std::runtime_error("hard rollback did not discard newer generation");
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"gen", "--rollback", "99"}, output, errors);
			if (status != 0)
				throw std::runtime_error("gen --rollback overflow should wrap to first");
		}

		// --- sync (validation only: missing config file) ---
		{
			std::ostringstream output;
			std::ostringstream errors;
			const int status = xenz::cli::run({"sync"}, output, errors);
			if (status != 1)
				throw std::runtime_error("sync missing config was not a runtime error");
		}

		// --- usage errors ---
		{
			std::ostringstream output;
			std::ostringstream errors;
			if (xenz::cli::run({}, output, errors) != 2)
				throw std::runtime_error("empty args was not a usage error");
		}
		{
			std::ostringstream output;
			std::ostringstream errors;
			if (xenz::cli::run({"unknown"}, output, errors) != 2)
				throw std::runtime_error("unknown command was not a usage error");
		}

		unsetenv("XENZ_GEN_DIR");
		std::filesystem::remove_all(baseDir, ec);
		std::cout << "cli tests passed\n";
		return 0;
	} catch (const std::exception& error) {
		unsetenv("XENZ_GEN_DIR");
		std::filesystem::remove_all(baseDir, ec);
		std::cerr << error.what() << '\n';
		return 1;
	}
}
