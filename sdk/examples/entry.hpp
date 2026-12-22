#pragma once
#include <filesystem>
#include <vector>
#include <string>
static int run(int, char **);
#ifdef _WIN32
int wmain(int argc, wchar_t **argv) {
    std::vector<std::string> storage;
    for (int i = 0; i < argc; ++i)
        storage.emplace_back(std::filesystem::path(argv[i]).u8string());
    std::vector<char *> args;
    for (auto &value : storage)
        args.push_back(value.data());
    args.push_back(nullptr);
    return run(argc, args.data());
}
#else
int main(int argc, char **argv) { return run(argc, argv); }
#endif
