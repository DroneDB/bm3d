// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The builder starts threads in one place, the executor (src/common/ordered_executor): the code that
// builds a model asks it for tasks. A thread or a task of the standard library started anywhere else
// would be work whose order the build does not control.

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

namespace fs = std::filesystem;

std::string readFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

TEST(ThreadUse, noCodeThatBuildsAModelStartsAThreadOrATask) {
    const fs::path folder = fs::path(BM3D_TEST_SOURCE_DIR) / "src" / "build";
    ASSERT_TRUE(fs::is_directory(folder));
    // what starts a thread or a task; reading how many threads the machine has is allowed
    const std::vector<std::string> forbidden = {"std::thread", "std::jthread", "std::async", "std::packaged_task",
                                                "std::promise", "pthread_create", "#include <thread>", "#include <future>",
                                                "#pragma omp"};
    int files = 0;
    for (const auto& entry : fs::recursive_directory_iterator(folder)) {
        const std::string extension = entry.path().extension().string();
        if (!entry.is_regular_file() || (extension != ".cpp" && extension != ".h"))
            continue;
        files++;
        const std::string text = readFile(entry.path());
        for (const std::string& word : forbidden) {
            size_t at = 0;
            while ((at = text.find(word, at)) != std::string::npos) {
                const std::string rest = text.substr(at, 64);
                // std::thread::hardware_concurrency() is a count, not a thread
                const bool counts = word == "std::thread" && rest.rfind("std::thread::hardware_concurrency", 0) == 0;
                // the include that goes with it
                const bool includeOfCount = word == "#include <thread>" && text.find("hardware_concurrency") != std::string::npos;
                if (!counts && !includeOfCount)
                    ADD_FAILURE() << entry.path().filename().string() << " uses " << word;
                at += word.size();
            }
        }
    }
    EXPECT_GT(files, 20) << "the folder was read";
}

}  // namespace
