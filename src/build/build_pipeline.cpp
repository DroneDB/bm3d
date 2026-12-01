// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later

#include "build_pipeline.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <thread>

#include "bm3d/version.h"
#include "input_reader.h"
#include "kdtree.h"
#include "model_builder.h"
#include "../common/error.h"
#include "../common/numeric.h"
#include "../common/pathutil.h"
#include "../format/bm3d_writer.h"
#include "../format/format_error.h"
#include "../format/metadata.h"
#include "../io/mesh/meshstream.h"

namespace bm3d::detail {

namespace {

//What the builder read of the input
SourceInfo sourceOf(const std::string &input, StreamSoup *stream) {
	SourceInfo source;
	source.name = pathToUtf8(pathFromUtf8(input).filename());
	if(!stream)
		return source;
	source.vertices = stream->vertexCount();
	source.faces = stream->size();
	for(int k = 0; k < 3; k++) {
		source.boundsMin[k] = stream->box.min[k];
		source.boundsMax[k] = stream->box.max[k];
		source.origin[k] = stream->origin().axis(k);
	}
	return source;
}

} //namespace

BuildPipeline::BuildPipeline(const BuildSettings &settings, const Logger &logger, const MeshLoaderRegistry &loaders,
                             const TryFunction &makeTry):
	settings_(settings), logger_(logger), loaders_(loaders), makeTry_(makeTry) {
}

std::string BuildPipeline::composeMetadata(const Attempt &attempt, const std::string &input, StreamSoup *stream,
                                           const std::vector<bm3d::JsonMember> &extraMetadata) const {
	const std::vector<BuildOption> options = {
		BuildOption::whole("threads", attempt.threads),
		BuildOption::whole("nodeFaces", attempt.nodeFaces),
		BuildOption::whole("topNodeFaces", settings_.topNodeFaces),
		BuildOption::whole("textureQuality", settings_.textureQuality),
		BuildOption::whole("maxNodeTextureSide", settings_.maxNodeTextureSide),
		BuildOption::fractional("scaling", settings_.scaling),
		BuildOption::fractional("adaptive", settings_.adaptive),
		BuildOption::whole("skipLevels", settings_.skipLevels),
		BuildOption::fractional("errorQ", settings_.compression.errorQ),
		BuildOption::whole("normalBits", settings_.compression.normalBits),
		BuildOption::whole("lumaBits", settings_.compression.colorBits[0]),
		BuildOption::whole("chromaBits", settings_.compression.colorBits[1]),
		BuildOption::whole("alphaBits", settings_.compression.colorBits[3]),
		BuildOption::fractional("texStep", settings_.compression.texStep),
	};

	const std::string metadata = bm3d::detail::composeMetadata(std::string("bm3d ") + BM3D_VERSION, options,
	                                                           sourceOf(input, stream), extraMetadata);
	try {
		checkMetadataLength(metadata.size());
	} catch(const MetadataTooLargeError &e) {
		throw ArgumentError(e.what());
	}
	return metadata;
}

std::string BuildPipeline::metadataProblem(const std::vector<bm3d::JsonMember> &extraMetadata) const {
	Attempt attempt;
	attempt.nodeFaces = settings_.nodeFaces;
	try {
		composeMetadata(attempt, std::string(), nullptr, extraMetadata);
	} catch(const ArgumentError &e) {
		return e.what();
	}
	return std::string();
}

void BuildPipeline::warnOfSinglePrecision(const std::string &input, const StreamSoup &stream, Run &run) const {
	if(run.precisionWarned || stream.origin().isZero() || !stream.hasSinglePrecisionPositions())
		return;
	run.precisionWarned = true;
	const InputOrigin &origin = stream.origin();
	warn(logger_, "the file " + input + " stores the positions of its vertices in single precision (32 bit floats) and "
	     "the model is far from 0: it is built around " + shortestText(origin.axis(0)) + " " + shortestText(origin.axis(1)) +
	     " " + shortestText(origin.axis(2)) + ", but the builder cannot recover the precision that the file lost, so the "
	     "vertices of the model are no finer than the file has them");
}

void BuildPipeline::buildOnce(const std::string &input, const std::string &output, const Attempt &attempt,
                              const std::vector<bm3d::JsonMember> &extraMetadata, Run &run) const {
	const uint64_t maxMemory = settings_.buildMemory();

	// Build a somewhat unique base name for cache files.
	// Place the out-of-core cache (stream + kd-tree) in the same directory as
	// the output, which under the DroneDB build pipeline is the per-build temp
	// folder. This keeps the (potentially multi-GB) scratch on the same large
	// volume as the result and lets it be reclaimed together with that folder,
	// instead of defaulting to the system temp dir. VirtualMemory uses an
	// absolute template prefix as-is.
	using Clock = std::chrono::steady_clock;
	const auto now = Clock::now().time_since_epoch().count();
	const std::string cacheDir = absoluteParentPath(output);
	const std::string cacheBase = cacheDir + "/bm3d_cache_" + std::to_string(static_cast<unsigned long long>(now));

	// Declared before the model builder, so that it outlives it as it always did
	std::unique_ptr<KDTreeSoup> tree;

	StreamSoup stream(cacheBase + "_stream", loaders_, logger_);
	stream.setMaxMemory(maxMemory);
	stream.setReadProgress(run.progress.work());
	{
		ProfileScope timed(run.profile.get(), ProfilePhase::ReadingMesh);
		readMesh(stream, input);
	}
	run.origin = stream.origin();
	warnOfSinglePrecision(input, stream, run);

	VertexLayout layout;
	layout.normals = true;
	layout.colors = stream.hasColors();
	layout.texCoords = stream.hasTextures() && attempt.withTextures;

	// Do not keep textures if they are not going to be used
	if(!layout.texCoords)
		stream.textures.clear();

	run.progress.meshRead(layout.texCoords);

	// The block is made before the hierarchy, so that one that does not fit is refused at once
	const std::string metadata = composeMetadata(attempt, input, &stream, extraMetadata);

	// Place the model's out-of-core caches (chunks + per-node texture file) in the same directory
	// as the output (the per-build temp folder), so they do not leak into the process working
	// directory and are reclaimed with it.
	const ColorSource colors = stream.hasFaceColors() ? ColorSource::Faces : ColorSource::Vertices;
	ModelBuilder model(settings_, attempt.threads, layout, colors, cacheDir, logger_, run.progress.work(), run.profile.get());
	if(layout.texCoords) {
		run.progress.begin(BuildPhase::ReadingTextures);
		ProfileScope timed(run.profile.get(), ProfilePhase::ReadingTextures);
		readingInput([&] { model.addTextures(stream.textures); });
	}

	tree.reset(new KDTreeSoup(cacheBase + "_tree", settings_.adaptive));
	tree->setMaxMemory(settings_.treeMemory());
	tree->setMaxWeight(attempt.nodeFaces);
	tree->texelWeight = settings_.texelWeight(attempt.nodeFaces);
	tree->maxTiledTexels = settings_.nodeTextureTexels();
	tree->setTrianglesPerBlock(attempt.nodeFaces);

	// Build the hierarchy
	run.progress.begin(BuildPhase::BuildingLevels);
	{
		ProfileScope timed(run.profile.get(), ProfilePhase::BuildingLevels);
		model.build(*tree, stream);
	}

	// The file is written under another name in its folder and given its name only once it is
	// complete: a save that fails (or a process killed while saving) leaves no half file under
	// the output name, and does not remove one an earlier build left there.
	run.progress.begin(BuildPhase::Saving);
	ProfileScope timed(run.profile.get(), ProfilePhase::Saving);
	model.save(output, metadata);
}

InputOrigin BuildPipeline::build(const std::string &input, const std::string &output, int threads,
                                 const std::vector<bm3d::JsonMember> &extraMetadata,
                                 const ProgressReporter::Callback &progress) const {
	Attempt attempt;
	attempt.threads = threads > 0 ? threads : int(std::max(1u, std::thread::hardware_concurrency()));
	attempt.nodeFaces = settings_.nodeFaces;
	const FallbackPolicy policy(attempt);
	Run run(progress);
	const TryFunction makeTry = makeTry_ ? makeTry_ : TryFunction([&](const Attempt &next, Run &current) {
		buildOnce(input, output, next, extraMetadata, current);
	});
	for(;;) {
		try {
			run.progress.beginAttempt();
			if(run.profile)
				run.profile->reset();
			makeTry(attempt, run);
			break;
		} catch(const TexturePackingError &error) {
			const auto retry = policy.after(attempt, error);
			if(!retry)
				throw;
			warn(logger_, retry->warning);
			attempt = retry->attempt;
		} catch(const NodeTooLargeError &error) {
			const FallbackPolicy::Retry retry = policy.after(attempt, error);
			warn(logger_, retry.warning);
			attempt = retry.attempt;
		}
	}

	//The file is made, complete and under its name, where it may have replaced an earlier one. What is
	//left to do is to tell the caller, who may throw at any of it: the file stays, because removing it
	//would leave the caller with neither. The last thing is the report that it is done, so that no
	//report of a build that is done comes before a warning that throws.
	for(const std::string &warning: policy.summary(attempt))
		warn(logger_, warning);
	if(run.profile)
		run.profile->report(logger_);
	run.progress.finish();
	return run.origin;
}

} //namespace
