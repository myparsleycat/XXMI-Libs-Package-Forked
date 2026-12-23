#include "Record.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace ShaderFingerprint;
namespace fs = std::filesystem;

static Record read_record(const fs::path &path)
{
	std::ifstream file(path, std::ios::binary | std::ios::ate);
	const std::streamoff size = file.tellg();
	if (size <= 0 || size > MaxRecordBytes)
		throw std::runtime_error("missing or oversized record");
	std::string text(size_t(size), '\0');
	file.seekg(0);
	if (file.read(text.data(), size))
		if (auto record = Decode(text))
			return std::move(*record);
	throw std::runtime_error("invalid or unsupported record");
}

int wmain(int argc, wchar_t **argv) try
{
	if (argc < 3 || std::wstring_view(argv[1]) != L"replay")
		throw std::runtime_error("usage: ShaderFingerprintTool replay <record.sfc | directory> ...");
	std::vector<fs::path> paths;
	for (int i = 2; i < argc; ++i) {
		if (fs::is_directory(argv[i])) {
			for (const auto &item : fs::directory_iterator(argv[i]))
				if (item.path().extension() == ".sfc")
					paths.push_back(item.path());
		} else
			paths.emplace_back(argv[i]);
	}
	if (paths.empty())
		throw std::runtime_error("no shader records");
	std::ranges::sort(paths);
	for (const auto &path : paths) {
		const auto record = read_record(path);
		const auto token = Token(record.features);
		std::cout << std::format("{} {:016x} {} {}\n", record.id, record.hash, record.entry, token.empty() ? "insufficient" : token);
	}
	return 0;
} catch (const std::exception &error) {
	std::cerr << error.what() << '\n';
	return 1;
}
