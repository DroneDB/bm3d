// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A process that is killed leaves none of its scratch files in their folder, whatever the moment of
// the kill. A file that had a name for a moment, even one removed right after the file was created,
// stays behind when the kill comes in that moment: the build's first scratch file is made next to the
// output just as the build starts, so a supervisor that kills the build at its first progress line
// left it there. The test does not wait for that moment by chance: a child process is killed by the
// system at the first name it removes from a folder (a seccomp filter on unlink), and by the test right
// after it made and wrote its scratch file. Linux only: there the file never has a name.

#ifdef __linux__

#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstddef>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "common/error.h"
#include "common/mappedfile.h"
#include "common/scratchfile.h"
#include "common/virtualarray.h"
#include "temp_dir.h"

namespace {

using namespace bm3d::detail;

constexpr int kNoFilter = 3;
constexpr int kThrew = 4;

// From here on the process is killed (SIGSYS) when it removes a name from a folder
bool killAtUnlink() {
    std::vector<sock_filter> filter = {BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr))};
    std::vector<long> calls = {__NR_unlinkat};
#ifdef __NR_unlink
    calls.push_back(__NR_unlink);
#endif
    for (long call : calls) {
        filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(call), 0, 1));
        filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));
    }
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    sock_fprog program{static_cast<unsigned short>(filter.size()), filter.data()};
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) == 0;
}

// Runs `make` in a child process that is killed at its first unlink, and by SIGKILL after `make`
// returns; the signal that ended the child, or its exit code when it exited
struct Ending {
    bool signalled = false;
    int code = 0;
};

Ending killedAfter(const std::function<void()>& make) {
    const pid_t child = fork();
    if (child == 0) {
        if (!killAtUnlink())
            _exit(kNoFilter);
        try {
            make();
        } catch (...) {
            _exit(kThrew);
        }
        raise(SIGKILL);
        _exit(0);
    }
    int status = 0;
    EXPECT_EQ(waitpid(child, &status, 0), child);
    if (WIFSIGNALED(status))
        return {true, WTERMSIG(status)};
    return {false, WEXITSTATUS(status)};
}

TEST(ScratchKill, aProcessKilledAtAnyMomentAfterItMadeAScratchFileLeavesNoFileInTheFolder) {
    const std::vector<std::pair<std::string, std::function<void(const std::string&)>>> makers = {
        {"MappedFile",
         [](const std::string& prefix) {
             MappedFile file;
             file.createTemporary(prefix);
             file.resize(4096);
             unsigned char* bytes = file.map(0, 4096);
             if (!bytes)
                 throw Error("could not map");
             std::memset(bytes, 1, 4096);
             file.unmap(bytes);
         }},
        {"ScratchFile",
         [](const std::string& prefix) {
             ScratchFile file;
             file.create(prefix);
             const std::string data(4096, 'x');
             file.append(data.data(), data.size());
         }},
        {"VirtualChunks",
         [](const std::string& prefix) {
             VirtualChunks chunks(prefix);
             const uint64_t chunk = chunks.addChunk(4096);
             std::memset(chunks.getChunk(chunk), 1, 4096);
         }},
    };
    for (const auto& maker : makers) {
        bm3dtest::TempDir dir;
        const std::string prefix = bm3dtest::pathToUtf8(dir.path() / "bm3d_cache_1_stream");
        const Ending ending = killedAfter([&] { maker.second(prefix); });
        if (!ending.signalled && ending.code == kNoFilter)
            GTEST_SKIP() << "the system takes no seccomp filter";
        EXPECT_FALSE(!ending.signalled && ending.code == kThrew) << maker.first << ": the scratch file was not made";
        EXPECT_TRUE(ending.signalled && ending.code == SIGKILL)
            << maker.first << ": the process removed a name from a folder (it was killed by "
            << (ending.signalled ? strsignal(ending.code) : "no signal") << ")";
        EXPECT_EQ(dir.list(), std::vector<std::string>{}) << maker.first;
    }
}

}  // namespace

#endif
