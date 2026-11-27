#pragma once

#include "previewmesh.h"

#include <QImage>
#include <QStringList>

// Geometry ambient occlusion baked from a reference mesh
// (docs/FO4-Conversion.md): rasterize a UV-space G-buffer (world position +
// normal), then shadow-test every texel against whole-mesh ortho depth maps
// from a sphere of directions — the depth-render approach from the spec, run
// on the CPU so the bake also works headless (`pbrm bake-ao`).
//
// Duplicate UV islands (vanilla stacks copies in 0-1 for reuse): islands
// whose footprints overlap form a group; every instance occludes, but the
// group's texels come from its brightest instance — a canonical bake instead
// of last-rasterized-wins garbage.
namespace GeometryAO {

struct Options {
    int mapSize = 512;        // baked AO resolution
    int depthSize = 512;      // per-direction depth map resolution
    int directions = 64;      // sphere directions (cosine-weighted by the surface normal)
    float bias = 0.005f;      // depth acceptance bias, in mesh-radius units
    float strength = 1.0f;    // final AO = ao^strength
    bool canonicalIslands = true;
    int dilate = 4;           // edge padding passes so bilinear sampling stays clean
    // Alpha-tested occluders: one entry per submesh (index-matched). A surface
    // with a coverage image and alphaRef >= 0 occludes only where the image's
    // alpha passes the test (alpha > alphaRef, FO4's GREATER); others are opaque.
    struct Surface {
        QImage coverage;
        int alphaRef = -1;
        float uOffset = 0, vOffset = 0, uScale = 1, vScale = 1; // the material's UV transform
    };
    QVector<Surface> surfaces;
    // Receivers: submesh indices whose UVs are baked. Empty = every submesh.
    // Every submesh still occludes; texels no receiver covers stay 255.
    QVector<int> receivers;
};

QImage bake(const PreviewMesh& mesh, const Options& options, QStringList* notes = nullptr);

// Fills options.surfaces from the mesh's NIF surfaces: the material (.bgsm,
// with its root chain) under dataRoot gives alphaTest/alphaTestRef and the
// diffuse texture; a material that cannot be read falls back to the NIF's
// NiAlphaProperty and texture-set slot 0. Unresolved coverage is reported in
// notes and the surface stays opaque.
void resolveSurfaces(const PreviewMesh& mesh, const QString& dataRoot, Options& options, QStringList* notes = nullptr);

// Receiver selection: comma-separated shape names or indices, and/or a
// material path substring (case-insensitive). Returns the matching indices.
QVector<int> selectSubmeshes(const PreviewMesh& mesh, const QString& shapes, const QString& material);

} // namespace GeometryAO
