#pragma once
#include "diagnostics.h"
#include "inspection.h"

void LoadSpanStats(
	const std::string& Path, const MemoryBus& Mem, const SldSymbolMap& Symbols, bool BoundSymbols, SpanStats& Out);
// One compact object per span, for the status and batch reports.
std::string SpanSummaryJson(const SpanStats& S);
// One line per span, for the terminal.
std::string SpanSummaryText(const SpanStats& S);
std::string SpanReportJson(
	const SpanStats& S, uint64_t FrameCycles, bool BoundSymbols, const InspectionIdentity& Identity);
