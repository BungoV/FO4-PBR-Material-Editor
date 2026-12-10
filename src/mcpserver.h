#pragma once

namespace PbrmMcp {

// Runs a Model Context Protocol (MCP 2024-11-05) JSON-RPC 2.0 server over
// stdin/stdout, exposing PBRM inspection, OpenPBR authoring, validation,
// texture inspection, CLI verb execution, and headless Vulkan preview rendering.
int runServer();

} // namespace PbrmMcp
