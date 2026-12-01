// Copyright (C) 2026 Digipa
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Derived from nexusbuilder.h and nexusbuilder.cpp of Nexus (Copyright (C) 2012 Federico Ponchio,
// ISTI - Italian National Research Council - Visual Computing Lab; GPL-2.0-or-later), see PROVENANCE.md.

#ifndef BM3D_MODEL_SAVER_H
#define BM3D_MODEL_SAVER_H

#include <string>

#include "build_workers.h"
#include "model_dag.h"
#include "node_texture_store.h"
#include "../common/work_progress.h"
#include "../compress/compressor.h"

namespace bm3d::detail {

//Writes the finished graph to a .bm3d file: finds the roots, sets the coordinate step of the model
//from the errors of the roots and of the leaves, compresses each node with corto, and hands the
//nodes, the patches and the textures to the Bm3dWriter, which names the file only once it is complete.
//The nodes are compressed on the threads of the build and written in the order of the graph, each followed
//by its texture (a texture that several nodes use, by the first of them; the textures that no node uses, at
//the end), so the file is the same with any number of threads.
class ModelSaver {
public:
	ModelSaver(const CompressionSettings &compression, BuildWorkers &workers):
		compression_(compression), workers_(workers) {}

	//Writes the model to the file `filename`, nodes compressed as the settings say; `metadata` is the
	//JSON object of the metadata block (see Bm3dWriter::finish). The file is written under another
	//name and renamed when it is complete. The graph is reversed and saturated; the errors of its
	//roots are replaced by their radius. progress, when not null, is told the nodes and the textures
	//written, as the work of the saving.
	void save(ModelDag &dag, NodeTextureStore &textures, const std::string &filename, const std::string &metadata,
	          WorkProgress *progress = nullptr) const;

private:
	CompressionSettings compression_;
	BuildWorkers &workers_;
};

} //namespace

#endif // BM3D_MODEL_SAVER_H
