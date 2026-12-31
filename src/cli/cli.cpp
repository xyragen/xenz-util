// Copyright (C) 2026 Xyragen
// Proprietary Software
// All Rights Reserved.
//
// Use of this software is permitted only as authorized
// under an applicable license agreement.
//
// Unauthorized copying, modification, or redistribution
// of the source code is prohibited.

#include "cli.hpp"

#include "boot/bootConfig.hpp"
#include "config/config.hpp"
#include "index/packageIndex.hpp"
#include "pkg/packageConfig.hpp"
#include "pkg/packagePatch.hpp"
#include "repo/sync.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <ostream>
#include <set>
#include <sched.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace xenz::cli {
namespace {

namespace fs = std::filesystem;

constexpr const char* defaultConfigPath = "/etc/xenz/xenz.conf";
constexpr const char* defaultMakeConfPath = "/etc/xenz/build/make.conf";

std::string configFilePath() {
	const char* overridePath = std::getenv("XENZ_CONFIG");
	if (overridePath && *overridePath)
		return overridePath;
	return defaultConfigPath;
}

std::string makeConfPath() {
	const char* overridePath = std::getenv("XENZ_MAKE_CONF");
	if (overridePath && *overridePath)
		return overridePath;
	return defaultMakeConfPath;
}

// Writes a default configuration file when the default path is missing.
// Errors are reported through error and leave the file absent.
bool writeDefaultConfig(const fs::path& path, std::string_view content, std::string& error) {
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	if (ec) {
		error = path.string() + ": cannot create configuration directory: " + ec.message();
		return false;
	}
	std::ofstream output(path, std::ios::binary);
	if (!output) {
		error = path.string() + ": cannot write default configuration";
		return false;
	}
	output << content;
	if (!output) {
		error = path.string() + ": failed while writing default configuration";
		return false;
	}
	return true;
}

// Loads xenz.conf, then overlays /etc/xenz/build/make.conf when it exists.
// With default paths, missing files are created from built-in defaults.
// When requireMain is false, missing xenz.conf falls back to defaults.
config::Config loadEffectiveConfig(bool requireMain) {
	config::Config settings{};
	const bool hasConfigOverride = [] {
		const char* value = std::getenv("XENZ_CONFIG");
		return value && *value;
	}();
	const bool hasMakeConfOverride = [] {
		const char* value = std::getenv("XENZ_MAKE_CONF");
		return value && *value;
	}();
	const bool defaultPaths = !hasConfigOverride && !hasMakeConfOverride;
	const auto configPath = configFilePath();
	const auto makeConf = makeConfPath();
	std::error_code ec;
	std::string writeError;
	if (!fs::exists(configPath, ec) && defaultPaths) {
		const auto defaultJobs =
			static_cast<std::size_t>(std::max(1u, std::thread::hardware_concurrency()));
		writeDefaultConfig(configPath, config::defaultConfigText(), writeError);
		if (!fs::exists(makeConf, ec))
			writeDefaultConfig(makeConf, config::defaultMakeConfText(defaultJobs), writeError);
	}
	if (fs::exists(configPath, ec)) {
		settings = config::load(configPath);
	} else if (requireMain) {
		if (!writeError.empty())
			throw std::runtime_error(writeError);
		throw std::runtime_error(configPath + ": cannot open configuration");
	}
	if (fs::exists(makeConf, ec)) {
		std::ifstream input(makeConf, std::ios::binary);
		if (!input)
			throw std::runtime_error(makeConf + ": cannot open configuration");
		std::ostringstream contents;
		contents << input.rdbuf();
		if (input.bad())
			throw std::runtime_error(makeConf + ": failed while reading configuration");
		config::applyMakeConf(settings, contents.str(), makeConf);
	}
	return settings;
}

int usage(std::ostream& errors) {
	errors << "usage: xenz pkg --search <query> [--index-file <path>]\n"
			  "usage: xenz pkg --install <category/package> [--root=<path>] [--chroot]\n"
			  "usage: xenz pkg --remove <category/package> [--root=<path>]\n"
			  "usage: xenz config --rebuild [--rebuild-specific-package=<category/package>] [--chroot]\n"
			  "usage: xenz sync\n"
			  "usage: xenz gen --list\n"
			  "usage: xenz gen --create\n"
			  "usage: xenz gen --rollback=<N> [--soft|--hard]\n";
	return 2;
}

bool hasParentTraversal(const fs::path& path) {
	for (const auto& part : path) {
		if (part == "..")
			return true;
	}
	return false;
}

bool validPackageId(std::string_view id) {
	const auto slash = id.find('/');
	if (slash == std::string_view::npos || slash == 0 || slash + 1 >= id.size())
		return false;
	if (id.find('/', slash + 1) != std::string_view::npos)
		return false;
	return true;
}

// Parses --root=<path> or --root <path> starting at arguments[start].
// Returns 2 on success, 2 on usage error with error set, 0 when not found.
int parseRootOption(const std::vector<std::string>& arguments, std::size_t start,
					fs::path& root, bool& found, std::string& error,
					bool* chrootOption = nullptr) {
	found = false;
	for (std::size_t i = start; i < arguments.size(); ++i) {
		if (arguments[i].starts_with("--root=")) {
			const auto value = arguments[i].substr(std::string_view("--root=").size());
			if (value.empty()) {
				error = "--root requires a path";
				return 2;
			}
			root = value;
			found = true;
		} else if (arguments[i] == "--root") {
			if (i + 1 >= arguments.size() || arguments[i + 1].empty()) {
				error = "--root requires a path";
				return 2;
			}
			root = arguments[++i];
			found = true;
		} else if (arguments[i] == "--chroot" && chrootOption) {
			*chrootOption = true;
		} else {
			error = "unknown option: " + arguments[i];
			return 2;
		}
	}
	return 0;
}

// Runs one shell command with an explicit environment and working directory.
// Returns the child exit status.
int runShellCommand(const std::string& command, const fs::path& workingDirectory,
					const std::map<std::string, std::string>& environment) {
	const pid_t child = fork();
	if (child < 0)
		throw std::runtime_error("cannot fork");
	if (child == 0) {
		if (!workingDirectory.empty() && chdir(workingDirectory.c_str()) != 0)
			_exit(125);
		for (const auto& [key, value] : environment)
			setenv(key.c_str(), value.c_str(), 1);
		execl("/bin/sh", "/bin/sh", "-c", command.c_str(), static_cast<char*>(nullptr));
		_exit(127);
	}

	int status = 0;
	while (waitpid(child, &status, 0) < 0) {
		if (errno == EINTR)
			continue;
		throw std::runtime_error("cannot wait for child process");
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return 1;
}

// Runs one shell command inside a private mount namespace with the target root
// as the chroot. Host /dev, /proc, and /sys are bind mounted for the build.
// Returns the child exit status.
int runChrootShellCommand(const std::string& command, const fs::path& root,
						  const fs::path& workingDirectoryInChroot,
						  const std::map<std::string, std::string>& environment) {
	const pid_t child = fork();
	if (child < 0)
		throw std::runtime_error("cannot fork");
	if (child == 0) {
		if (unshare(CLONE_NEWNS) != 0)
			_exit(125);
		mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr);
		static const char* const mounts[] = {"/dev", "/proc", "/sys"};
		for (const char* source : mounts) {
			const auto target = root / (source + 1);
			::mkdir(target.c_str(), 0755);
			if (mount(source, target.c_str(), nullptr, MS_BIND | MS_REC, nullptr) != 0)
				_exit(125);
		}
		if (chdir(root.c_str()) != 0 || chroot(".") != 0 || chdir("/") != 0)
			_exit(125);
		::mkdir("/tmp", 0755);
		if (!workingDirectoryInChroot.empty() &&
			chdir(workingDirectoryInChroot.c_str()) != 0)
			_exit(125);
		setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
		setenv("HOME", "/root", 1);
		setenv("TMPDIR", "/tmp", 1);
		for (const auto& [key, value] : environment)
			setenv(key.c_str(), value.c_str(), 1);
		execl("/bin/sh", "/bin/sh", "-c", command.c_str(), static_cast<char*>(nullptr));
		_exit(127);
	}

	int status = 0;
	while (waitpid(child, &status, 0) < 0) {
		if (errno == EINTR)
			continue;
		throw std::runtime_error("cannot wait for child process");
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return 1;
}

void verifyChrootRoot(const fs::path& root) {
	if (geteuid() != 0)
		throw std::runtime_error("--chroot requires root privileges");
	std::error_code ec;
	if (!fs::is_directory(root, ec))
		throw std::runtime_error("--chroot target root is not a directory: " + root.string());
	const auto shell = root / "usr/bin/sh";
	const auto fallbackShell = root / "bin/sh";
	if (!fs::exists(shell, ec) && !fs::exists(fallbackShell, ec))
		throw std::runtime_error("--chroot target root has no /bin/sh or /usr/bin/sh");
}

void runBuildSteps(const std::string& label, const std::vector<std::string>& steps,
				   const fs::path& workingDirectory,
				   const std::map<std::string, std::string>& environment,
				   const fs::path& chrootRoot = {}) {
	std::size_t index = 0;
	for (const auto& command : steps) {
		++index;
		int status = 0;
		if (chrootRoot.empty()) {
			status = runShellCommand(command, workingDirectory, environment);
		} else {
			const auto relative = workingDirectory.lexically_relative(chrootRoot);
			if (relative.empty() || *relative.begin() == "..")
				throw std::runtime_error("build workdir is outside the chroot root");
			status = runChrootShellCommand(command, chrootRoot, fs::path("/") / relative,
										   environment);
		}
		if (status != 0)
			throw std::runtime_error(label + " " + std::to_string(index) + " failed with status " +
									 std::to_string(status));
	}
}

// ---------------------------------------------------------------------------
// pkg --search
// ---------------------------------------------------------------------------

int search(const std::vector<std::string>& arguments, std::ostream& output, std::ostream& errors) {
	if (arguments.size() < 3 || arguments[2].empty() || arguments[2].starts_with("--"))
		return usage(errors);
	const std::string query = arguments[2];
	std::vector<std::string> indexPaths;
	for (std::size_t i = 3; i < arguments.size(); ++i) {
		if (arguments[i] == "--index-file") {
			if (i + 1 >= arguments.size() || arguments[i + 1].empty())
				return usage(errors);
			indexPaths.push_back(arguments[++i]);
		} else if (arguments[i].starts_with("--index-file=")) {
			const auto path = arguments[i].substr(std::string_view("--index-file=").size());
			if (path.empty())
				return usage(errors);
			indexPaths.push_back(path);
		} else {
			return usage(errors);
		}
	}
	if (indexPaths.empty()) {
		const auto config = loadEffectiveConfig(false);
		const fs::path syncedIndex("/var/db/xenz/index/index.yml");
		std::error_code indexEc;
		if (fs::exists(syncedIndex, indexEc)) {
			indexPaths.push_back(syncedIndex.string());
		} else if (!config.repos.localIsoPkgs.empty()) {
			indexPaths.push_back(
				(fs::path(config.repos.localIsoPkgs) / "index.yml").string());
		} else {
			indexPaths.push_back(syncedIndex.string());
		}
	}

	std::size_t totalMatches = 0;
	for (const auto& path : indexPaths) {
		const auto index = index::loadPackageIndex(path);
		const auto matches = index::searchPackages(index, query);
		for (const auto* package : matches) {
			output << package->category << '/' << package->name << '\t' << package->version << '\t'
				   << package->description << '\n';
		}
		totalMatches += matches.size();
	}
	if (totalMatches == 0)
		output << "No packages found.\n";
	return 0;
}

// ---------------------------------------------------------------------------
// pkg --install / --remove
// ---------------------------------------------------------------------------

const index::PackageMetadata* findPackage(const index::PackageIndex& indexData,
										  const std::string& packageId) {
	for (const auto& pkg : indexData.packages) {
		if (pkg.category + '/' + pkg.name == packageId)
			return &pkg;
	}
	return nullptr;
}

fs::path installedManifestPath(const fs::path& root, const std::string& packageId) {
	return root / "var/db/xenz/installed" / packageId;
}

fs::path providedMarkerPath(const fs::path& root, const std::string& packageId) {
	return root / "var/db/xenz/provided" / packageId;
}

fs::path buildEnvSnapshotPath(const fs::path& root, const std::string& packageId) {
	return root / "var/db/xenz/build-env" / packageId;
}

// Selects the recipe directory for a package. A recipe in the configured
// local overlay takes precedence over the recipe stored under the target root.
// A synced repository checkout is used when present; the ISO snapshot under
// local_iso_pkgs is the fallback before the first sync.
fs::path recipeDirectory(const fs::path& root, const config::Config& settings,
						 const std::string& category, const std::string& name) {
	std::error_code ec;
	if (!settings.repos.localOverlay.empty()) {
		const fs::path overlay(settings.repos.localOverlay);
		if (hasParentTraversal(overlay))
			throw std::runtime_error("local_overlay path must not contain ..");
		const auto candidate = overlay / category / name;
		if (fs::exists(candidate / "pkg_config.yml", ec))
			return candidate;
	}
	const auto rootRecipe = root / "var/db/xenz/pkgs" / category / name;
	if (fs::exists(rootRecipe / "pkg_config.yml", ec))
		return rootRecipe;
	if (!settings.repos.localIsoPkgs.empty()) {
		const fs::path localIso(settings.repos.localIsoPkgs);
		if (hasParentTraversal(localIso))
			throw std::runtime_error("local_iso_pkgs path must not contain ..");
		const auto candidate = localIso / category / name;
		if (fs::exists(candidate / "pkg_config.yml", ec))
			return candidate;
	}
	const auto rootCacheRecipe = root / "var/cache/xenz/pkgs" / category / name;
	if (fs::exists(rootCacheRecipe / "pkg_config.yml", ec))
		return rootCacheRecipe;
	return rootRecipe;
}

// Selects the package index for a target root. A synced repository index wins;
// the ISO snapshot is used until the first sync.
fs::path packageIndexPath(const fs::path& root, const config::Config& settings) {
	std::error_code ec;
	const auto synced = root / "var/db/xenz/index/index.yml";
	if (fs::exists(synced, ec))
		return synced;
	if (!settings.repos.localIsoPkgs.empty()) {
		const auto configured = fs::path(settings.repos.localIsoPkgs) / "index.yml";
		if (fs::exists(configured, ec))
			return configured;
		const auto cached = root / "var/cache/xenz/pkgs/index.yml";
		if (fs::exists(cached, ec))
			return cached;
	}
	return synced;
}

void writeBuildEnvSnapshot(const fs::path& path,
							const std::map<std::string, std::string>& environment) {
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	std::ofstream snapshot(path);
	if (!snapshot)
		throw std::runtime_error("cannot write build environment snapshot: " + path.string());
	for (const auto& [key, value] : environment)
		snapshot << key << '=' << value << '\n';
	if (!snapshot)
		throw std::runtime_error("failed to write build environment snapshot: " + path.string());
}

std::map<std::string, std::string> readBuildEnvSnapshot(const fs::path& path) {
	std::map<std::string, std::string> environment;
	std::ifstream snapshot(path);
	if (!snapshot)
		return environment;
	std::string line;
	while (std::getline(snapshot, line)) {
		const auto equals = line.find('=');
		if (equals == std::string::npos)
			continue;
		environment[line.substr(0, equals)] = line.substr(equals + 1);
	}
	return environment;
}

std::vector<std::string> readManifestPaths(const fs::path& path) {
	std::vector<std::string> paths;
	std::ifstream manifest(path);
	if (!manifest)
		return paths;
	std::string line;
	while (std::getline(manifest, line)) {
		if (!line.empty())
			paths.push_back(line);
	}
	return paths;
}

// A package is satisfied when its installed manifest exists or when a marker
// records that the package is provided by the build environment.
bool packageSatisfied(const fs::path& root, const std::string& packageId) {
	std::error_code ec;
	return fs::exists(installedManifestPath(root, packageId), ec) ||
		   fs::exists(providedMarkerPath(root, packageId), ec);
}

// Returns package ids with dependencies first and the target last.
// Dependencies that are already installed or provided are skipped.
std::vector<std::string> resolveInstalOrder(const index::PackageIndex& indexData,
											const std::string& targetId, const fs::path& root,
											std::ostream& errors) {
	std::map<std::string, const index::PackageMetadata*> byId;
	for (const auto& pkg : indexData.packages)
		byId[pkg.category + '/' + pkg.name] = &pkg;

	std::vector<std::string> order;
	std::set<std::string> done;
	std::set<std::string> active;

	std::function<bool(const std::string&)> visit = [&](const std::string& id) {
		if (done.count(id))
			return true;
		if (id != targetId && packageSatisfied(root, id)) {
			done.insert(id);
			return true;
		}
		if (!active.insert(id).second) {
		errors << "xenz: dependency cycle involving " << id << '\n';
			return false;
		}
		const auto it = byId.find(id);
		if (it == byId.end()) {
			errors << "xenz: unknown dependency: " << id << '\n';
			return false;
		}
		std::set<std::string> deps(it->second->buildDependencies.begin(),
								   it->second->buildDependencies.end());
		deps.insert(it->second->runtimeDependencies.begin(),
					it->second->runtimeDependencies.end());
		for (const auto& dep : deps) {
			if (!visit(dep))
				return false;
		}
		active.erase(id);
		done.insert(id);
		order.push_back(id);
		return true;
	};

	if (!visit(targetId))
		return {};
	return order;
}

void copyTreeToRoot(const fs::path& staging, const fs::path& root,
					std::vector<std::string>& installedPaths) {
	std::error_code ec;
	if (!fs::exists(staging, ec))
		return;
	for (const auto& entry : fs::recursive_directory_iterator(staging)) {
		// Keep the entry name as staged; resolving symlinks here would map a
		// link onto its target and overwrite the target file.
		const auto relative = entry.path().lexically_relative(staging);
		if (relative.empty() || *relative.begin() == "..")
			throw std::runtime_error("cannot compute staged path");
		const auto destination = root / relative;
		if (entry.is_symlink()) {
			fs::create_directories(destination.parent_path(), ec);
			if (fs::exists(destination, ec) || fs::is_symlink(destination, ec))
				fs::remove(destination, ec);
			fs::create_symlink(fs::read_symlink(entry.path()), destination, ec);
			if (ec)
				throw std::runtime_error("cannot install symlink " + relative.string() + ": " +
										 ec.message());
			installedPaths.push_back(relative.generic_string());
		} else if (entry.is_directory()) {
			fs::create_directories(destination, ec);
			if (ec)
				throw std::runtime_error("cannot create directory " + relative.string() + ": " +
										 ec.message());
		} else {
			fs::create_directories(destination.parent_path(), ec);
			fs::copy_file(entry.path(), destination, fs::copy_options::overwrite_existing, ec);
			if (ec)
				throw std::runtime_error("cannot install file " + relative.string() + ": " +
										 ec.message());
			installedPaths.push_back(relative.generic_string());
		}
	}
}

void installOne(const fs::path& root, const index::PackageMetadata& metadata,
				const config::Config& settings, std::ostream& output, bool useChroot = false) {
	const std::string packageId = metadata.category + '/' + metadata.name;
	const auto packageDir =
		recipeDirectory(root, settings, metadata.category, metadata.name);
	const auto configPath = packageDir / "pkg_config.yml";
	if (!fs::exists(configPath))
		throw std::runtime_error("package config not found: " + configPath.string());

	const auto buildBase = root / "var/db/xenz/build" / metadata.category / metadata.name;
	const auto sourceDir = buildBase / "src";
	const auto stagingDir = buildBase / "stage";
	std::error_code ec;
	fs::remove_all(buildBase, ec);
	fs::create_directories(sourceDir, ec);
	fs::create_directories(stagingDir, ec);

	output << "Building " << packageId << "...\n";
	if (pkg::applyPackagePatch(configPath.string(), sourceDir.string()) != 0)
		throw std::runtime_error("packagepatch apply failed for " + packageId);

	const auto buildSettings = pkg::loadPackageBuildConfig(configPath.string());
	const auto buildRoot = sourceDir / buildSettings.workDir;
	if (!fs::is_directory(buildRoot))
		throw std::runtime_error("build workdir not found: " + buildRoot.string());

	fs::path chrootRoot;
	if (useChroot) {
		chrootRoot = fs::weakly_canonical(root);
		verifyChrootRoot(chrootRoot);
	}

	const auto buildEnvironment =
		config::resolveBuildEnvironment(settings, packageId, buildSettings.env);
	auto environment = buildEnvironment;
	if (chrootRoot.empty()) {
		environment["DESTDIR"] = stagingDir.string();
	} else {
		const auto relativeStaging = stagingDir.lexically_relative(chrootRoot);
		if (relativeStaging.empty() || *relativeStaging.begin() == "..")
			throw std::runtime_error("staging directory is outside the chroot root");
		environment["DESTDIR"] = (fs::path("/") / relativeStaging).string();
	}

	runBuildSteps("build step", buildSettings.steps, buildRoot, environment, chrootRoot);
	runBuildSteps("install step", buildSettings.installSteps, buildRoot, environment, chrootRoot);

	std::vector<std::string> installedPaths;
	copyTreeToRoot(stagingDir, root, installedPaths);

	const auto manifestPath =
		root / "var/db/xenz/installed" / metadata.category / metadata.name;
	fs::create_directories(manifestPath.parent_path(), ec);
	std::ofstream manifest(manifestPath);
	if (!manifest)
		throw std::runtime_error("cannot write installed manifest: " + manifestPath.string());
	for (const auto& path : installedPaths)
		manifest << path << '\n';
	writeBuildEnvSnapshot(buildEnvSnapshotPath(root, packageId), buildEnvironment);

	fs::remove_all(buildBase, ec);
	output << "Installed " << packageId << " (" << installedPaths.size() << " files).\n";
}

int install(const std::vector<std::string>& arguments, std::ostream& output, std::ostream& errors) {
	if (arguments.size() < 3 || arguments[2].empty())
		return usage(errors);

	fs::path root = "/";
	bool rootFound = false;
	bool useChroot = false;
	std::string optionError;
	if (parseRootOption(arguments, 3, root, rootFound, optionError, &useChroot) != 0) {
		errors << "xenz: " << optionError << '\n';
		return 2;
	}

	const std::string packageId = arguments[2];
	if (!validPackageId(packageId)) {
		errors << "xenz: invalid package identifier: " << packageId << '\n';
		return 2;
	}

	const auto settings = loadEffectiveConfig(false);

	const auto indexData = index::loadPackageIndex(
		packageIndexPath(root, settings).string());
	if (!findPackage(indexData, packageId)) {
		errors << "xenz: package not found: " << packageId << '\n';
		return 1;
	}

	std::error_code ec;
	if (fs::exists(installedManifestPath(root, packageId), ec)) {
		output << packageId << " is already installed.\n";
		return 0;
	}

	if (useChroot) {
		const auto chrootRoot = fs::weakly_canonical(root);
		verifyChrootRoot(chrootRoot);
	}

	const auto order = resolveInstalOrder(indexData, packageId, root, errors);
	if (order.empty())
		return 1;

	for (const auto& id : order) {
		const auto* metadata = findPackage(indexData, id);
		if (!metadata)
			throw std::runtime_error("package vanished: " + id);
		installOne(root, *metadata, settings, output, useChroot);
		fs::remove(providedMarkerPath(root, id), ec);
	}
	return 0;
}

int remove(const std::vector<std::string>& arguments, std::ostream& output, std::ostream& errors) {
	if (arguments.size() < 3 || arguments[2].empty())
		return usage(errors);

	fs::path root = "/";
	bool rootFound = false;
	std::string optionError;
	if (parseRootOption(arguments, 3, root, rootFound, optionError) != 0) {
		errors << "xenz: " << optionError << '\n';
		return 2;
	}

	const std::string packageId = arguments[2];
	if (!validPackageId(packageId)) {
		errors << "xenz: invalid package identifier: " << packageId << '\n';
		return 2;
	}

	const auto settings = loadEffectiveConfig(false);
	const auto indexData = index::loadPackageIndex(
		packageIndexPath(root, settings).string());
	const auto* target = findPackage(indexData, packageId);
	if (!target) {
		errors << "xenz: package not found: " << packageId << '\n';
		return 1;
	}

	const auto manifestPath =
		root / "var/db/xenz/installed" / target->category / target->name;
	std::ifstream manifest(manifestPath);
	if (!manifest) {
		errors << "xenz: package is not installed: " << packageId << '\n';
		return 1;
	}

	std::error_code ec;
	std::size_t removed = 0;
	std::string relative;
	while (std::getline(manifest, relative)) {
		if (relative.empty())
			continue;
		const auto path = root / relative;
		fs::remove(path, ec);
		if (ec) {
			errors << "xenz: cannot remove " << path.string() << ": " << ec.message() << '\n';
			return 1;
		}
		++removed;
	}
	manifest.close();
	fs::remove(manifestPath, ec);
	fs::remove(buildEnvSnapshotPath(root, packageId), ec);
	output << "Removed " << packageId << " (" << removed << " files).\n";
	return 0;
}

// Reinstall one package while keeping the old files until the new build succeeds.
void rebuildInstalledPackage(const fs::path& root, const index::PackageMetadata& metadata,
							 const config::Config& settings, std::ostream& output,
							 bool useChroot = false) {
	const std::string packageId = metadata.category + '/' + metadata.name;
	const auto oldPaths = readManifestPaths(installedManifestPath(root, packageId));
	installOne(root, metadata, settings, output, useChroot);
	const auto newPaths = readManifestPaths(installedManifestPath(root, packageId));
	const std::set<std::string> kept(newPaths.begin(), newPaths.end());
	std::error_code ec;
	for (const auto& relative : oldPaths) {
		if (kept.count(relative))
			continue;
		fs::remove(root / relative, ec);
		if (ec)
			throw std::runtime_error("cannot remove stale packaged file " + relative + ": " +
									 ec.message());
	}
}

std::vector<std::string> installedPackageIds(const fs::path& root) {
	std::vector<std::string> ids;
	std::error_code ec;
	const auto installedDir = root / "var/db/xenz/installed";
	if (!fs::exists(installedDir, ec))
		return ids;
	for (const auto& entry : fs::recursive_directory_iterator(installedDir, ec)) {
		if (ec)
			break;
		if (!entry.is_regular_file(ec) || ec)
			continue;
		const auto relative = entry.path().lexically_relative(installedDir).generic_string();
		if (validPackageId(relative))
			ids.push_back(relative);
	}
	std::sort(ids.begin(), ids.end());
	return ids;
}

// ---------------------------------------------------------------------------
// config --rebuild
// ---------------------------------------------------------------------------

int configRebuild(const std::vector<std::string>& arguments, std::ostream& output,
				  std::ostream& errors) {
	std::string specificPackage;
	bool useChroot = false;
	for (std::size_t i = 2; i < arguments.size(); ++i) {
		if (arguments[i] == "--chroot") {
			useChroot = true;
		} else if (arguments[i].starts_with("--rebuild-specific-package=")) {
			const auto value =
				arguments[i].substr(std::string_view("--rebuild-specific-package=").size());
			if (value.empty() || !validPackageId(value)) {
				errors << "xenz: invalid package identifier: " << value << '\n';
				return 2;
			}
			specificPackage = value;
		} else {
			return usage(errors);
		}
	}

	const auto config = loadEffectiveConfig(true);
	fs::path root = "/";
	if (const char* overrideRoot = std::getenv("XENZ_ROOT"); overrideRoot && *overrideRoot)
		root = overrideRoot;

	std::vector<std::string> packages;
	if (!specificPackage.empty()) {
		std::error_code ec;
		if (!fs::exists(installedManifestPath(root, specificPackage), ec)) {
			errors << "xenz: package is not installed: " << specificPackage << '\n';
			return 1;
		}
		packages.push_back(specificPackage);
	} else {
		packages = installedPackageIds(root);
	}

	const auto buildEnv =
		config::resolveBuildEnvironment(config, specificPackage.empty() ? "" : specificPackage);
	const auto envPath = root / "etc/xenz/build/build.env";
	std::error_code ec;
	fs::create_directories(envPath.parent_path(), ec);
	std::ofstream envFile(envPath);
	if (!envFile) {
		errors << "xenz: cannot write build environment file: " << envPath.string() << '\n';
		return 1;
	}
	for (const auto& [key, value] : buildEnv)
		envFile << key << '=' << value << '\n';
	if (!envFile) {
		errors << "xenz: failed to write build environment file: " << envPath.string() << '\n';
		return 1;
	}

	std::size_t rebuilt = 0;
	if (!packages.empty()) {
		const auto indexData =
			index::loadPackageIndex(packageIndexPath(root, config).string());
		for (const auto& packageId : packages) {
			const auto* metadata = findPackage(indexData, packageId);
			if (!metadata)
				throw std::runtime_error("package not found in index: " + packageId);
			const auto recipePath =
				recipeDirectory(root, config, metadata->category, metadata->name) /
				"pkg_config.yml";
			if (!fs::exists(recipePath))
				throw std::runtime_error("package config not found: " + recipePath.string());
			const auto buildSettings = pkg::loadPackageBuildConfig(recipePath.string());
			const auto resolved =
				config::resolveBuildEnvironment(config, packageId, buildSettings.env);
			const auto snapshotPath = buildEnvSnapshotPath(root, packageId);
			std::error_code snapshotEc;
			const bool haveSnapshot = fs::exists(snapshotPath, snapshotEc);
			const auto oldSnapshot = readBuildEnvSnapshot(snapshotPath);
			if (!haveSnapshot)
				writeBuildEnvSnapshot(snapshotPath, resolved);
			const bool changed = haveSnapshot && oldSnapshot != resolved;
			if (!changed && specificPackage.empty())
				continue;
			rebuildInstalledPackage(root, *metadata, config, output, useChroot);
			++rebuilt;
		}
	}

	output << "Rebuilt build environment";
	if (!specificPackage.empty())
		output << " for " << specificPackage;
	output << " (" << rebuilt << " packages).\n";
	return 0;
}

// ---------------------------------------------------------------------------
// sync
// ---------------------------------------------------------------------------

int sync(std::ostream& output, std::ostream& errors) {
	try {
		const auto settings = loadEffectiveConfig(true);
		const auto result = repo::sync(settings);
		output << "Synchronized index and package repositories";
		if (result.indexCloned || result.packagesCloned)
			output << " (cloned missing repositories)";
		output << ".\n";
		return 0;
	} catch (const std::exception& error) {
		errors << "xenz: " << error.what() << '\n';
		return 1;
	}
}

// ---------------------------------------------------------------------------
// gen --list / --rollback
// ---------------------------------------------------------------------------

fs::path generationRoot() {
	const char* overridePath = std::getenv("XENZ_GEN_DIR");
	if (overridePath && *overridePath)
		return overridePath;
	return "/var/db/xenz/generations";
}

std::size_t generationNumber(const std::string& name) {
	if (!name.starts_with("gen-") || name.size() == 4)
		return 0;
	std::size_t number = 0;
	for (const char c : name.substr(4)) {
		if (c < '0' || c > '9')
			return 0;
		number = number * 10 + static_cast<std::size_t>(c - '0');
	}
	return number;
}

std::vector<std::string> listGenerationDirs(const fs::path& genDir) {
	std::error_code ec;
	std::vector<std::string> generations;
	if (!fs::exists(genDir, ec) || ec)
		return generations;
	for (const auto& entry : fs::directory_iterator(genDir, ec)) {
		if (ec)
			break;
		if (!entry.is_directory(ec) || ec)
			continue;
		const auto name = entry.path().filename().string();
		if (name.starts_with("gen-") && name.find(".tmp") == std::string::npos)
			generations.push_back(name);
	}
	std::sort(generations.begin(), generations.end(), [](const std::string& left,
														 const std::string& right) {
		const auto leftNumber = generationNumber(left);
		const auto rightNumber = generationNumber(right);
		if (leftNumber != rightNumber)
			return leftNumber < rightNumber;
		return left < right;
	});
	return generations;
}

// Regenerates the initramfs and rewrites the GRUB generation menu after the
// active generation changes. Does nothing when the target root has no kernel.
bool updateGenerationBoot(const fs::path& root, const fs::path& genDir,
						  const std::string& current, const boot::BootInfo& info) {
	if (!info.kernelInstalled)
		return false;
	const auto settings = loadEffectiveConfig(false);
	const auto& tool = settings.system.initramfs;
	if (!boot::initramfsToolInstalled(root, tool))
		throw std::runtime_error("initramfs tool not found in target root: " + tool);
	if (info.kernelRelease.empty())
		throw std::runtime_error("cannot determine kernel release for initramfs regeneration");
	const auto command = boot::initramfsCommand(tool, info.kernelRelease);
	const auto canonicalRoot = fs::weakly_canonical(root);
	int status = 0;
	if (canonicalRoot == "/") {
		status = runShellCommand(command, "/", {});
	} else {
		if (geteuid() != 0)
			throw std::runtime_error(
				"regenerating initramfs for a target root requires root privileges");
		verifyChrootRoot(canonicalRoot);
		status = runChrootShellCommand(command, canonicalRoot, "/", {});
	}
	if (status != 0)
		throw std::runtime_error("initramfs regeneration failed with status " +
								 std::to_string(status));
	boot::writeGrubConfig(root, listGenerationDirs(genDir), current, info);
	return true;
}

std::string readCurrentGeneration(const fs::path& genDir) {
	std::ifstream file(genDir / "current");
	std::string value;
	std::getline(file, value);
	return value;
}

std::string nextGenerationName(const fs::path& genDir) {
	std::size_t highest = 0;
	std::error_code ec;
	if (fs::exists(genDir, ec)) {
		for (const auto& entry : fs::directory_iterator(genDir, ec)) {
			if (ec)
				break;
			if (!entry.is_directory(ec) || ec)
				continue;
			const auto name = entry.path().filename().string();
			if (!name.starts_with("gen-") || name.size() == 4)
				continue;
			std::size_t number = 0;
			bool digits = true;
			for (const char c : name.substr(4)) {
				if (c < '0' || c > '9') {
					digits = false;
					break;
				}
				number = number * 10 + static_cast<std::size_t>(c - '0');
			}
			if (digits && number > highest)
				highest = number;
		}
	}
	return "gen-" + std::to_string(highest + 1);
}

// Keeps file content once under generations/objects. Equal content reuses an
// existing object; different content with the same hash gets a suffix.
std::string storeGenerationObject(const fs::path& genDir, const std::string& content) {
	const auto objects = genDir / "objects";
	std::error_code ec;
	fs::create_directories(objects, ec);
	const auto digest = std::hash<std::string>{}(content);
	std::ostringstream base;
	base << std::hex << digest;
	for (std::size_t attempt = 0;; ++attempt) {
		const auto name = attempt == 0 ? base.str() : base.str() + "-" + std::to_string(attempt);
		const auto path = objects / name;
		if (fs::exists(path, ec)) {
			std::ifstream existing(path, std::ios::binary);
			std::ostringstream buffer;
			buffer << existing.rdbuf();
			if (buffer.str() == content)
				return name;
			continue;
		}
		std::ofstream object(path, std::ios::binary);
		if (!object || !object.write(content.data(), static_cast<std::streamsize>(content.size())))
			throw std::runtime_error("cannot write generation object: " + path.string());
		return name;
	}
}

void copyDirectoryContents(const fs::path& from, const fs::path& to) {
	std::error_code ec;
	if (!fs::is_directory(from, ec))
		return;
	for (const auto& entry : fs::recursive_directory_iterator(from, ec)) {
		if (ec)
			break;
		const auto relative = entry.path().lexically_relative(from);
		const auto destination = to / relative;
		if (entry.is_directory(ec) && !ec) {
			fs::create_directories(destination, ec);
		} else if (entry.is_regular_file(ec) && !ec) {
			fs::create_directories(destination.parent_path(), ec);
			fs::copy_file(entry.path(), destination, fs::copy_options::overwrite_existing,
						  ec);
		}
		if (ec)
			throw std::runtime_error("cannot copy generation data: " + ec.message());
	}
}

bool safeManifestPath(const std::string& relative) {
	if (relative.empty() || relative.front() == '/' ||
		relative.find('\\') != std::string::npos || relative.find('\0') != std::string::npos)
		return false;
	const fs::path path(relative);
	return !hasParentTraversal(path);
}

int genCreate(std::ostream& output, std::ostream& errors) {
	fs::path root = "/";
	if (const char* overrideRoot = std::getenv("XENZ_ROOT"); overrideRoot && *overrideRoot)
		root = overrideRoot;
	const auto genDir = generationRoot();
	const auto genName = nextGenerationName(genDir);
	const auto stagedDir = genDir / (genName + ".tmp");
	const auto finalDir = genDir / genName;
	std::error_code ec;
	fs::create_directories(genDir, ec);
	fs::remove_all(stagedDir, ec);
	fs::create_directories(stagedDir, ec);
	if (ec) {
		errors << "xenz: cannot prepare generation directory: " << ec.message() << '\n';
		return 1;
	}

	const auto installedIds = installedPackageIds(root);
	std::size_t storedFiles = 0;
	std::size_t skippedFiles = 0;
	std::size_t objectCount = 0;
	std::ofstream filesManifest(stagedDir / "files.manifest");
	if (!filesManifest)
		throw std::runtime_error("cannot write generation file manifest");

	for (const auto& packageId : installedIds) {
		const auto manifestPath = installedManifestPath(root, packageId);
		const auto packageManifestTarget = stagedDir / "packages" / packageId;
		fs::create_directories(packageManifestTarget.parent_path(), ec);
		fs::copy_file(manifestPath, packageManifestTarget, fs::copy_options::overwrite_existing,
					  ec);
		if (ec)
			throw std::runtime_error("cannot store package manifest: " + ec.message());

		const auto snapshotPath = buildEnvSnapshotPath(root, packageId);
		if (fs::exists(snapshotPath, ec)) {
			const auto snapshotTarget = stagedDir / "build-env" / packageId;
			fs::create_directories(snapshotTarget.parent_path(), ec);
			fs::copy_file(snapshotPath, snapshotTarget,
						  fs::copy_options::overwrite_existing, ec);
			if (ec)
				throw std::runtime_error("cannot store build environment snapshot: " +
										 ec.message());
		}

		std::ifstream manifest(manifestPath);
		std::string relative;
		while (std::getline(manifest, relative)) {
			if (relative.empty())
				continue;
			if (!safeManifestPath(relative))
				throw std::runtime_error("unsafe path in installed manifest: " + relative);
			const auto source = root / relative;
			std::error_code kindEc;
			const auto status = fs::symlink_status(source, kindEc);
			if (kindEc || !fs::exists(status)) {
				++skippedFiles;
				continue;
			}
			std::string content;
			const char* type = "file";
			if (fs::is_symlink(status)) {
				type = "link";
				content = fs::read_symlink(source, kindEc).generic_string();
			} else if (fs::is_regular_file(status)) {
				std::ifstream input(source, std::ios::binary);
				std::ostringstream buffer;
				buffer << input.rdbuf();
				content = buffer.str();
			} else {
				++skippedFiles;
				continue;
			}
			if (kindEc)
				throw std::runtime_error("cannot read generation input " + relative + ": " +
									 kindEc.message());
			const auto object = storeGenerationObject(genDir, content);
			filesManifest << relative << '\t' << type << '\t' << object << '\n';
			++storedFiles;
		}
	}
	filesManifest.close();
	if (!filesManifest)
		throw std::runtime_error("failed to write generation file manifest");

	const auto configPath = fs::path(configFilePath());
	if (fs::exists(configPath, ec)) {
		const auto target = stagedDir / "config/xenz.conf";
		fs::create_directories(target.parent_path(), ec);
		fs::copy_file(configPath, target, fs::copy_options::overwrite_existing, ec);
		if (ec)
			throw std::runtime_error("cannot store configuration in generation: " +
									 ec.message());
	}
	const auto makeConf = fs::path(makeConfPath());
	if (fs::exists(makeConf, ec)) {
		const auto target = stagedDir / "config/build/make.conf";
		fs::create_directories(target.parent_path(), ec);
		fs::copy_file(makeConf, target, fs::copy_options::overwrite_existing, ec);
		if (ec)
			throw std::runtime_error("cannot store make.conf in generation: " +
									 ec.message());
	}

	const auto bootInfo = boot::detectBootInfo(root);
	if (bootInfo.kernelInstalled)
		boot::writeBootInfo(stagedDir, bootInfo);

	if (fs::exists(genDir / "objects", ec)) {
		for (const auto& entry : fs::directory_iterator(genDir / "objects", ec)) {
			if (!ec && entry.is_regular_file(ec) && !ec)
				++objectCount;
		}
	}

	fs::rename(stagedDir, finalDir, ec);
	if (ec) {
		errors << "xenz: cannot create generation: " << ec.message() << '\n';
		return 1;
	}

	bool bootUpdated = false;
	if (bootInfo.kernelInstalled) {
		try {
			bootUpdated = updateGenerationBoot(root, genDir, genName, bootInfo);
		} catch (const std::exception& error) {
			fs::remove_all(finalDir, ec);
			throw std::runtime_error(std::string("cannot update boot configuration: ") +
									 error.what());
		}
	}

	// Keep the active directory as a copy of the newest generation.
	const auto activeDir = genDir / "active";
	const auto activeStaged = genDir / "active.new";
	fs::remove_all(activeStaged, ec);
	copyDirectoryContents(finalDir, activeStaged);
	fs::remove_all(activeDir, ec);
	fs::rename(activeStaged, activeDir, ec);
	if (ec) {
		errors << "xenz: cannot activate generation: " << ec.message() << '\n';
		return 1;
	}
	{
		std::ofstream currentFile(genDir / "current");
		if (!currentFile)
			throw std::runtime_error("cannot write current generation marker");
		currentFile << genName << '\n';
	}

	output << "Created generation " << genName << " (" << installedIds.size() << " packages, "
		   << storedFiles << " files, " << objectCount << " objects)";
	if (skippedFiles > 0)
		output << ", " << skippedFiles << " missing files skipped";
	output << ".\n";
	if (bootUpdated)
		output << "Updated boot configuration for " << genName << ".\n";
	return 0;
}

int genList(std::ostream& output, std::ostream&) {
	const auto genDir = generationRoot();
	const auto generations = listGenerationDirs(genDir);
	if (generations.empty()) {
		output << "No generations found.\n";
		return 0;
	}
	const auto current = readCurrentGeneration(genDir);
	for (const auto& name : generations) {
		std::error_code ec;
		std::uintmax_t size = 0;
		for (const auto& entry : fs::recursive_directory_iterator(genDir / name, ec)) {
			if (ec)
				break;
			if (entry.is_regular_file(ec) && !ec)
				size += entry.file_size(ec);
		}
		output << name << '\t' << (name == current ? "active" : "inactive") << '\t' << size
			   << " bytes\n";
	}
	return 0;
}

int genRollback(const std::vector<std::string>& arguments, std::ostream& output,
				std::ostream& errors) {
	int rollbackN = 0;
	bool haveRollback = false;
	bool hard = false;

	for (std::size_t i = 1; i < arguments.size(); ++i) {
		if (arguments[i].starts_with("--rollback=")) {
			const auto value = arguments[i].substr(std::string_view("--rollback=").size());
			if (value.empty())
				return usage(errors);
			try {
				rollbackN = std::stoi(value);
			} catch (const std::exception&) {
				errors << "xenz: invalid rollback count: " << value << '\n';
				return 2;
			}
			haveRollback = true;
		} else if (arguments[i] == "--rollback") {
			if (i + 1 >= arguments.size())
				return usage(errors);
			try {
				rollbackN = std::stoi(arguments[++i]);
			} catch (const std::exception&) {
				errors << "xenz: invalid rollback count: " << arguments[i] << '\n';
				return 2;
			}
			haveRollback = true;
		} else if (arguments[i] == "--hard") {
			hard = true;
		} else if (arguments[i] == "--soft") {
			hard = false;
		} else {
			return usage(errors);
		}
	}

	if (!haveRollback) {
		errors << "xenz: --rollback=<N> is required\n";
		return 2;
	}
	if (rollbackN <= 0) {
		errors << "xenz: rollback count must be positive\n";
		return 2;
	}

	const auto genDir = generationRoot();
	const auto generations = listGenerationDirs(genDir);
	if (generations.empty()) {
		errors << "xenz: no generations found\n";
		return 1;
	}
	fs::path root = "/";
	if (const char* overrideRoot = std::getenv("XENZ_ROOT"); overrideRoot && *overrideRoot)
		root = overrideRoot;

	const std::size_t currentIndex = generations.size() - 1;
	const std::size_t targetIndex = (rollbackN > static_cast<int>(currentIndex))
										? 0
										: currentIndex - static_cast<std::size_t>(rollbackN);
	const std::string targetGen = generations[targetIndex];
	const auto targetDir = genDir / targetGen;
	std::error_code ec;
	if (!fs::is_directory(targetDir, ec)) {
		errors << "xenz: rollback target not found: " << targetDir.string() << '\n';
		return 1;
	}

	boot::BootInfo bootInfo;
	const auto currentBoot = boot::detectBootInfo(root);
	if (currentBoot.kernelInstalled &&
		(!boot::readBootInfo(targetDir, bootInfo) || !bootInfo.kernelInstalled))
		bootInfo = currentBoot;

	const auto activeDir = genDir / "active";
	const auto stagedDir = genDir / "active.new";

	// Save the active generation before switching when doing a soft rollback.
	if (!hard && fs::is_directory(activeDir, ec)) {
		const auto stamp = std::to_string(
			std::chrono::system_clock::now().time_since_epoch().count());
		const auto savedDir = genDir / ("saved-" + stamp);
		fs::copy(activeDir, savedDir, fs::copy_options::recursive, ec);
		if (ec) {
			errors << "xenz: cannot save current generation: " << ec.message() << '\n';
			return 1;
		}
	}

	fs::remove_all(stagedDir, ec);
	fs::copy(targetDir, stagedDir, fs::copy_options::recursive, ec);
	if (ec) {
		errors << "xenz: cannot stage rollback target: " << ec.message() << '\n';
		return 1;
	}
	fs::remove_all(activeDir, ec);
	if (ec) {
		errors << "xenz: cannot remove active directory: " << ec.message() << '\n';
		return 1;
	}
	fs::rename(stagedDir, activeDir, ec);
	if (ec) {
		errors << "xenz: cannot activate rollback target: " << ec.message() << '\n';
		return 1;
	}

	if (hard) {
		for (std::size_t i = targetIndex + 1; i < generations.size(); ++i) {
			fs::remove_all(genDir / generations[i], ec);
			if (ec) {
				errors << "xenz: cannot discard generation " << generations[i] << ": "
					   << ec.message() << '\n';
				return 1;
			}
		}
	}

	bool bootUpdated = false;
	if (bootInfo.kernelInstalled) {
		try {
			bootUpdated = updateGenerationBoot(root, genDir, targetGen, bootInfo);
		} catch (const std::exception& error) {
			throw std::runtime_error(std::string("cannot update boot configuration: ") +
									 error.what());
		}
	}

	{
		std::ofstream currentFile(genDir / "current");
		if (!currentFile)
			throw std::runtime_error("cannot write current generation marker");
		currentFile << targetGen << '\n';
	}

	output << "Rolled back " << rollbackN << " generation(s) to " << targetGen
		   << (hard ? " (hard)" : " (soft)") << ".\n";
	if (bootUpdated)
		output << "Updated boot configuration for " << targetGen << ".\n";
	return 0;
}

} // namespace

int run(const std::vector<std::string>& arguments, std::ostream& output, std::ostream& errors) {
	try {
		if (arguments.empty())
			return usage(errors);

		if (arguments[0] == "pkg") {
			if (arguments.size() < 2)
				return usage(errors);
			if (arguments[1] == "--search")
				return search(arguments, output, errors);
			if (arguments[1] == "--install")
				return install(arguments, output, errors);
			if (arguments[1] == "--remove")
				return remove(arguments, output, errors);
			return usage(errors);
		}

		if (arguments[0] == "config") {
			if (arguments.size() < 2 || arguments[1] != "--rebuild")
				return usage(errors);
			return configRebuild(arguments, output, errors);
		}

		if (arguments[0] == "sync")
			return sync(output, errors);

		if (arguments[0] == "gen") {
			if (arguments.size() < 2)
				return usage(errors);
			if (arguments[1] == "--list")
				return genList(output, errors);
			if (arguments[1] == "--create") {
				if (arguments.size() != 2)
					return usage(errors);
				return genCreate(output, errors);
			}
			if (arguments[1] == "--rollback" || arguments[1].starts_with("--rollback="))
				return genRollback(arguments, output, errors);
			return usage(errors);
		}

		return usage(errors);
	} catch (const std::exception& error) {
		errors << "xenz: " << error.what() << '\n';
		return 1;
	}
}

} // namespace xenz::cli
