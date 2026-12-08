#pragma once
#include <stdint.h>
#include <string>
#include <functional>
#include "inspection.h"
#include "output_paths.h"
struct SldSymbolMap;
struct Z80State;
struct IoContext;
struct RunSummary;
struct TraceWriter;

// Artifact writers share the CLI's live machine and native dump serializer.
struct BatchArtifacts
{
	OutputPaths Paths;
	std::function<bool(const std::string&, std::string&)> Checkpoint;
	std::function<bool(const std::string&, const std::string&, std::string&)> Capture;
};

// A finite, replayable experiment on one loaded machine. Returns 0 on
// success, 3 on I/O error, 4 on invalid input, 9 on a failed run/assertion.
int RunBatch(const std::string& Path, const std::string& ReportPath, Z80State& Cpu, IoContext& Io, uint64_t& Budget,
	TraceWriter* Trace, RunSummary& Summary, const SldSymbolMap& Symbols, bool BoundSymbols,
	const InspectionIdentity& Identity = {}, const BatchArtifacts& Artifacts = {});
