#pragma once

#include <filesystem>

namespace ddcoop::test {

int emitGoldenFile(const std::filesystem::path& outPath);
int verifyGoldenFile(const std::filesystem::path& inPath);

} // namespace ddcoop::test
