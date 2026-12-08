#include "span_report.h"
#include "diagnostic_json.h"
#include <trace/sld.h>
#include <cstdio>

using namespace DiagnosticJson;
namespace
{
struct Place
{
	uint16_t Pc = 0;
	int Page = -1;
	std::string Symbol;
};

// A location is {"pc":N} with an optional Next "page", or {"symbol":"Name"}.
Place Location(const JsonValue& V, const MemoryBus& Mem, const SldSymbolMap& Symbols, bool BoundSymbols)
{
	Fields(V, {"pc", "page", "symbol"});
	Place P;
	if (V.Find("symbol"))
	{
		if (V.Find("pc") || V.Find("page"))
		{
			throw std::runtime_error("a span location uses symbol or pc/page, not both");
		}
		// Measuring writes nothing to the guest, so symbols from a plain --sld
		// are accepted; the report's identity then says they are unverified.
		(void)BoundSymbols;
		if (Symbols.SymbolCount() == 0)
		{
			throw std::runtime_error("symbolic span requires --sld or --build-manifest");
		}
		SldSymbolMap::Symbol S;
		std::string Error;
		P.Symbol = String(V, "symbol");
		if (!Symbols.Resolve(P.Symbol, S, Error))
		{
			throw std::runtime_error(Error);
		}
		if (S.Value > 65535)
		{
			throw std::runtime_error("span symbol is not a 16-bit address: " + P.Symbol);
		}
		P.Pc = uint16_t(S.Value);
		// The page narrows the match only where the same address can hold different code.
		P.Page = Mem.IsNext() ? S.Page : -1;
		return P;
	}
	P.Pc = uint16_t(Num(V, "pc", 65535));
	if (V.Find("page"))
	{
		if (!Mem.IsNext())
		{
			throw std::runtime_error("a span page requires a Next machine");
		}
		P.Page = int(Num(V, "page", unsigned(Mem.GetEffectiveRamPages() - 1)));
	}
	return P;
}

struct Figures
{
	uint64_t Median = 0, P95 = 0;
};

// Percentiles come from the retained samples; the other figures are exact.
Figures Percentiles(const SpanStats::Span& S)
{
	Figures F;
	if (S.Samples.empty())
	{
		return F;
	}
	std::vector<uint32_t> Sorted = S.Samples;
	std::sort(Sorted.begin(), Sorted.end());
	F.Median = Sorted[(Sorted.size() - 1) / 2];
	F.P95 = Sorted[(Sorted.size() - 1) * 95 / 100];
	return F;
}

std::string Percent(uint64_t Cycles, uint64_t Budget)
{
	if (!Budget)
	{
		return "null";
	}
	char B[32];
	snprintf(B, sizeof(B), "%.2f", 100.0 * double(Cycles) / double(Budget));
	return B;
}

std::string PlaceJson(const Place& P)
{
	return "{\"pc\":" + std::to_string(P.Pc) + ",\"page\":" + (P.Page < 0 ? "null" : std::to_string(P.Page)) +
		   ",\"symbol\":" + (P.Symbol.empty() ? "null" : Quote(P.Symbol)) + '}';
}

std::string Body(const SpanStats::Span& S)
{
	const Figures F = Percentiles(S);
	const bool Any = S.Count != 0;
	const auto Value = [&](uint64_t V)
	{
		return Any ? std::to_string(V) : std::string("null");
	};
	return "\"count\":" + std::to_string(S.Count) + ",\"min\":" + Value(S.Min) + ",\"median\":" + Value(F.Median) +
		   ",\"p95\":" + Value(F.P95) + ",\"max\":" + Value(S.Max) + ",\"budget_cycles\":" +
		   (S.Budget ? std::to_string(S.Budget) : "null") + ",\"max_percent\":" +
		   (Any ? Percent(S.Max, S.WorstBudget) : "null") + ",\"over_budget\":" + std::to_string(S.OverBudget);
}
} // namespace

void LoadSpanStats(
	const std::string& Path, const MemoryBus& Mem, const SldSymbolMap& Symbols, bool BoundSymbols, SpanStats& Out)
{
	const auto Root = Read(Path, 65536);
	Fields(Root, {"version", "max_samples", "spans"});
	if (Num(Root, "version", 1) != 1)
	{
		throw std::runtime_error("span statistics version must be 1");
	}
	SpanStats D;
	if (Root.Find("max_samples"))
	{
		D.MaxSamples = Num(Root, "max_samples", 1048576);
	}
	const auto& List = Required(Root, "spans");
	if (!List.IsArray() || List.m_A.empty() || List.m_A.size() > 16)
	{
		throw std::runtime_error("spans must be an array of 1..16 spans");
	}
	std::set<std::string> Names;
	for (const auto& V : List.m_A)
	{
		Fields(V, {"name", "start", "end", "budget_cycles"});
		SpanStats::Span S;
		S.Name = String(V, "name");
		if (S.Name.empty() || S.Name.size() > 128 || !Names.insert(S.Name).second)
		{
			throw std::runtime_error("span names must be unique, 1..128 bytes");
		}
		const Place Start = Location(Required(V, "start"), Mem, Symbols, BoundSymbols);
		// Without "end" the span is the period between visits to "start".
		const Place End = V.Find("end") ? Location(*V.Find("end"), Mem, Symbols, BoundSymbols) : Start;
		S.StartPc = Start.Pc;
		S.StartPage = Start.Page;
		S.StartSymbol = Start.Symbol;
		S.EndPc = End.Pc;
		S.EndPage = End.Page;
		S.EndSymbol = End.Symbol;
		if (V.Find("budget_cycles"))
		{
			S.FixedBudget = Number(Required(V, "budget_cycles"), uint64_t(1) << 40);
			if (!S.FixedBudget)
			{
				throw std::runtime_error("budget_cycles must be positive; omit it to use the frame period");
			}
		}
		D.Spans.push_back(std::move(S));
	}
	D.Arm();
	Out = std::move(D);
}

std::string SpanSummaryJson(const SpanStats& D)
{
	std::string R = "[";
	for (size_t I = 0; I < D.Spans.size(); ++I)
	{
		R += std::string(I ? "," : "") + "{\"name\":" + Quote(D.Spans[I].Name) + ',' + Body(D.Spans[I]) + '}';
	}
	return R + ']';
}

std::string SpanSummaryText(const SpanStats& D)
{
	std::string R;
	for (const auto& S : D.Spans)
	{
		char B[512];
		if (!S.Count)
		{
			snprintf(B, sizeof(B), "span %s: never completed%s\n", S.Name.c_str(),
				S.Open ? " (open at the end of the run)" : " (start never reached)");
		}
		else
		{
			const Figures F = Percentiles(S);
			snprintf(B, sizeof(B),
				"span %s: n=%llu min=%llu median=%llu p95=%llu max=%llu (%s) over=%llu worst_at_cycle=%llu\n",
				S.Name.c_str(), (unsigned long long)S.Count, (unsigned long long)S.Min, (unsigned long long)F.Median,
				(unsigned long long)F.P95, (unsigned long long)S.Max,
				S.WorstBudget ? (Percent(S.Max, S.WorstBudget) + "% of " + std::to_string(S.WorstBudget)).c_str()
							  : "no budget",
				(unsigned long long)S.OverBudget, (unsigned long long)S.WorstStartCycle);
		}
		R += B;
	}
	return R;
}

std::string SpanReportJson(
	const SpanStats& D, uint64_t FrameCycles, bool BoundSymbols, const InspectionIdentity& Identity)
{
	std::string R =
		"{\"version\":1,\"initial_cycle\":" + std::to_string(D.InitialCycle) +
		",\"identity\":" + InspectionIdentityJson(Identity, BoundSymbols) +
		",\"span_semantics\":\"cycles from the first T-state of the start instruction to the first T-state of the "
		"end instruction, including interrupts, DMA and contention in between\","
		"\"budget_semantics\":\"budget_cycles, or the frame interrupt period when each span closed\","
		"\"frame_cycles\":" + std::to_string(FrameCycles) + ",\"spans\":[";
	for (size_t I = 0; I < D.Spans.size(); ++I)
	{
		const auto& S = D.Spans[I];
		const Figures F = Percentiles(S);
		char Mean[32];
		snprintf(Mean, sizeof(Mean), "%.1f", S.Count ? double(S.Total) / double(S.Count) : 0.0);
		R += std::string(I ? "," : "") + "{\"name\":" + Quote(S.Name) +
			 ",\"start\":" + PlaceJson({S.StartPc, S.StartPage, S.StartSymbol}) +
			 ",\"end\":" + PlaceJson({S.EndPc, S.EndPage, S.EndSymbol}) + ',' + Body(S) +
			 ",\"mean\":" + (S.Count ? Mean : "null") + ",\"total\":" + std::to_string(S.Total) +
			 ",\"median_percent\":" + (S.Count ? Percent(F.Median, S.Budget) : "null") +
			 ",\"worst\":" +
			 (S.Count ? "{\"cycles\":" + std::to_string(S.Max) + ",\"start_cycle\":" +
							std::to_string(S.WorstStartCycle) + ",\"start_emulated_ns\":" +
							std::to_string(S.WorstStartNanos) + ",\"budget_cycles\":" +
							(S.WorstBudget ? std::to_string(S.WorstBudget) : "null") + '}'
					  : "null") +
			 ",\"reentered\":" + std::to_string(S.Reentered) +
			 ",\"open_at_end\":" + (S.Open ? "true" : "false") +
			 ",\"retained_samples\":" + std::to_string(S.Samples.size()) +
			 ",\"omitted_samples\":" + std::to_string(S.OmittedSamples) + '}';
	}
	return R + "]}";
}
