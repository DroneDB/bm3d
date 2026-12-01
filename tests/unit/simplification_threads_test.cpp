// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The nodes of a level are simplified on several threads at once. The simplification keeps its working
// data (the marks of the heap, the temporary quadrics, the vertices it locks) per thread, so what a
// thread simplifies is what it gives when it is the only one: the triangles that come out are the
// same, bit for bit, whether other simplifications run at the same time or not.

#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "build/mesh.h"
#include "build/tmesh.h"
#include "model_files.h"

namespace {

using namespace bm3d::detail;

// The corners of a wave of n x n squares as a soup, with texture coordinates from the position, and
// a different shape for each `seed`
std::vector<Triangle> soupOf(int n, int seed) {
    std::vector<Triangle> triangles;
    for (const auto& corners : bm3dtest::waveTriangles(n)) {
        Triangle triangle = {};
        for (int k = 0; k < 3; k++) {
            triangle.vertices[k].v[0] = corners[size_t(k)][0] * float(1 + seed % 3);
            triangle.vertices[k].v[1] = corners[size_t(k)][1];
            triangle.vertices[k].v[2] = corners[size_t(k)][2] * float(1 + seed % 5) + float(seed % 7) * 0.01f * corners[size_t(k)][0];
            triangle.vertices[k].t[0] = corners[size_t(k)][0];
            triangle.vertices[k].t[1] = corners[size_t(k)][1];
            for (int c = 0; c < 4; c++)
                triangle.vertices[k].c[c] = 255;
        }
        triangle.node = 1;
        triangle.tex = 0;
        triangles.push_back(triangle);
    }
    return triangles;
}

std::vector<unsigned char> bytesOf(const std::vector<Triangle>& triangles) {
    std::vector<unsigned char> bytes(triangles.size() * sizeof(Triangle));
    if (!triangles.empty())
        std::memcpy(bytes.data(), triangles.data(), bytes.size());
    return bytes;
}

// What the simplification of a mesh of the soup gives: the triangles, and its error
struct Simplified {
    std::vector<unsigned char> triangles;
    float error = 0;
    bool operator==(const Simplified& other) const {
        return triangles == other.triangles && std::memcmp(&error, &other.error, sizeof error) == 0;
    }
};

Simplified simplifyPlain(std::vector<Triangle> triangles, int target) {
    uint32_t size = uint32_t(triangles.size());
    Soup soup(triangles.data(), &size, size);
    Mesh mesh;
    mesh.load(soup, ColorSource::Vertices);
    mesh.lockVertices();
    mesh.quadricInit();
    Simplified result;
    result.error = mesh.simplify(uint16_t(target), Mesh::QUADRICS);
    std::vector<Triangle> out(size_t(mesh.fn));
    mesh.getTriangles(out.data(), 0);
    result.triangles = bytesOf(out);
    return result;
}

Simplified simplifyTextured(std::vector<Triangle> triangles, int target) {
    uint32_t size = uint32_t(triangles.size());
    Soup soup(triangles.data(), &size, size);
    TMesh mesh;
    mesh.load(soup, ColorSource::Vertices);
    Simplified result;
    result.error = mesh.simplify(uint32_t(target), TMesh::QUADRICS);
    std::vector<Triangle> out(size_t(mesh.fn));
    mesh.getTriangles(out.data(), 0);
    result.triangles = bytesOf(out);
    return result;
}

template <class Simplify>
void expectTheSameWhenTheyRunTogether(Simplify simplify) {
    constexpr int kJobs = 8;
    constexpr int kRounds = 3;
    std::vector<std::vector<Triangle>> inputs;
    std::vector<Simplified> serial;
    for (int job = 0; job < kJobs; job++) {
        inputs.push_back(soupOf(14 + job, job));
        serial.push_back(simplify(inputs.back(), int(inputs.back().size() / 4)));
        ASSERT_FALSE(serial.back().triangles.empty());
    }
    for (int round = 0; round < kRounds; round++) {
        std::vector<Simplified> together(kJobs);
        std::vector<std::thread> threads;
        for (int job = 0; job < kJobs; job++)
            threads.emplace_back([&, job] { together[size_t(job)] = simplify(inputs[size_t(job)], int(inputs[size_t(job)].size() / 4)); });
        for (std::thread& thread : threads)
            thread.join();
        for (int job = 0; job < kJobs; job++)
            EXPECT_TRUE(together[size_t(job)] == serial[size_t(job)]) << "job " << job << ", round " << round;
    }
}

TEST(SimplificationThreads, aMeshWithoutTextureGivesTheSameWhenOthersAreSimplifiedAtTheSameTime) {
    expectTheSameWhenTheyRunTogether(simplifyPlain);
}

TEST(SimplificationThreads, aMeshWithTextureGivesTheSameWhenOthersAreSimplifiedAtTheSameTime) {
    expectTheSameWhenTheyRunTogether(simplifyTextured);
}

TEST(SimplificationThreads, aThreadThatSimplifiesAfterAnotherDidGivesTheSameAsTheFirst) {
    // the marks and the temporary data are a thread's: what an earlier simplification left in them changes nothing
    const std::vector<Triangle> input = soupOf(16, 3);
    const Simplified first = simplifyTextured(input, int(input.size() / 4));
    simplifyTextured(soupOf(20, 1), 200);
    simplifyPlain(soupOf(20, 2), 200);
    EXPECT_TRUE(simplifyTextured(input, int(input.size() / 4)) == first);
    Simplified plain;
    std::thread other([&] {
        simplifyPlain(soupOf(12, 4), 100);
        plain = simplifyPlain(input, int(input.size() / 4));
    });
    other.join();
    EXPECT_TRUE(plain == simplifyPlain(input, int(input.size() / 4)));
}

}  // namespace
