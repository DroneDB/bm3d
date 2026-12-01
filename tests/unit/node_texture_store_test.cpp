// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The encoded textures of the nodes are kept in a scratch file, whatever the order they are stored in.

#include <gtest/gtest.h>

#include "build/node_texture_store.h"
#include "temp_dir.h"

namespace {

using namespace bm3d::detail;

TEST(NodeTextureStore, aTextureIsReadBackFromWhereItWasStoredWhateverTheOrderItWasStoredIn) {
    bm3dtest::TempDir dir;
    NodeTextureStore store(bm3dtest::pathToUtf8(dir.file("textures")));
    const size_t first = store.reserve(), second = store.reserve(), third = store.reserve();
    EXPECT_EQ(store.count(), 3u);
    store.store(second, {2, 2, 2, 2});
    store.store(first, {1});
    store.store(third, {});
    std::vector<unsigned char> back;
    store.read(first, back);
    EXPECT_EQ(back, (std::vector<unsigned char>{1}));
    store.read(second, back);
    EXPECT_EQ(back, (std::vector<unsigned char>{2, 2, 2, 2}));
    store.read(third, back);
    EXPECT_TRUE(back.empty());
}

}  // namespace
